#include "stok/asset/material_asset.hpp"

#include "stok/core/assert.hpp"
#include "stok/core/profile.hpp"

#include <bit>
#include <cmath>
#include <cstring>
#include <format>

namespace stok {

static_assert(std::endian::native == std::endian::little, "the cooked material payload is written as raw little-endian memory");

namespace {

constexpr uint32_t FLAG_DOUBLE_SIDED = 1u << 0;

bool fail(std::string *error, std::string message) {
    if (error != nullptr) {
        *error = std::move(message);
    }
    return false;
}

bool finite(const float *values, size_t count) {
    for (size_t i = 0; i < count; ++i) {
        if (!std::isfinite(values[i])) {
            return false;
        }
    }
    return true;
}

template <typename T> void put(uint8_t *out, size_t offset, T value) {
    std::memcpy(out + offset, &value, sizeof(T));
}

template <typename T> T get(const uint8_t *in, size_t offset) {
    T value;
    std::memcpy(&value, in + offset, sizeof(T));
    return value;
}

} // namespace

std::vector<uint8_t> writeMaterialPayload(const MaterialData &material) {
    STOK_PROFILE_ZONE("asset writeMaterialPayload");
    STOK_ASSERT(!material.shader.empty() && material.shader.size() < MATERIAL_SHADER_NAME_BYTES, "the shader name '{}' needs 1..31 characters",
                material.shader);
    std::vector<uint8_t> out(MATERIAL_PAYLOAD_BYTES, 0);
    std::memcpy(out.data(), material.shader.data(), material.shader.size());
    for (size_t i = 0; i < 4; ++i) {
        put(out.data(), 32 + i * 4, material.baseColorFactor[i]);
    }
    for (size_t i = 0; i < 3; ++i) {
        put(out.data(), 48 + i * 4, material.emissiveFactor[i]);
    }
    put(out.data(), 60, material.alphaCutoff);
    put(out.data(), 64, material.metallicFactor);
    put(out.data(), 68, material.roughnessFactor);
    put(out.data(), 72, static_cast<uint32_t>(material.alphaMode));
    put(out.data(), 76, material.doubleSided ? FLAG_DOUBLE_SIDED : 0u);
    for (size_t i = 0; i < MATERIAL_TEXTURE_COUNT; ++i) {
        put(out.data(), 80 + i * 16, material.textures[i].high);
        put(out.data(), 88 + i * 16, material.textures[i].low);
    }
    return out;
}

std::optional<MaterialData> readMaterialPayload(std::span<const uint8_t> payload, std::string *error) {
    STOK_PROFILE_ZONE("asset readMaterialPayload");
    if (payload.size() != MATERIAL_PAYLOAD_BYTES) {
        fail(error, std::format("material payload is {} bytes, expected {}", payload.size(), MATERIAL_PAYLOAD_BYTES));
        return std::nullopt;
    }
    const uint8_t *in = payload.data();
    MaterialData material;

    size_t length = 0;
    while (length < MATERIAL_SHADER_NAME_BYTES && in[length] != 0) {
        ++length;
    }
    if (length == 0 || length == MATERIAL_SHADER_NAME_BYTES) {
        fail(error, "material payload: the shader name is empty or not NUL-terminated");
        return std::nullopt;
    }
    for (size_t i = length; i < MATERIAL_SHADER_NAME_BYTES; ++i) {
        if (in[i] != 0) {
            fail(error, "material payload: bytes after the shader name are not zero");
            return std::nullopt;
        }
    }
    material.shader.assign(reinterpret_cast<const char *>(in), length);

    for (size_t i = 0; i < 4; ++i) {
        material.baseColorFactor[i] = get<float>(in, 32 + i * 4);
    }
    for (size_t i = 0; i < 3; ++i) {
        material.emissiveFactor[i] = get<float>(in, 48 + i * 4);
    }
    material.alphaCutoff = get<float>(in, 60);
    material.metallicFactor = get<float>(in, 64);
    material.roughnessFactor = get<float>(in, 68);
    if (!finite(material.baseColorFactor, 4) || !finite(material.emissiveFactor, 3) || !std::isfinite(material.metallicFactor) ||
        !std::isfinite(material.roughnessFactor)) {
        fail(error, "material payload: a factor is not a finite number");
        return std::nullopt;
    }
    if (!(material.alphaCutoff >= 0.0f && material.alphaCutoff <= 1.0f)) {
        fail(error, std::format("material payload: alpha cutoff {} is outside 0..1", material.alphaCutoff));
        return std::nullopt;
    }
    const uint32_t mode = get<uint32_t>(in, 72);
    if (mode > static_cast<uint32_t>(AlphaMode::Blend)) {
        fail(error, std::format("material payload: unknown alpha mode {}", mode));
        return std::nullopt;
    }
    material.alphaMode = static_cast<AlphaMode>(mode);
    const uint32_t flags = get<uint32_t>(in, 76);
    if ((flags & ~FLAG_DOUBLE_SIDED) != 0) {
        fail(error, std::format("material payload: unknown flag bits 0x{:X}", flags));
        return std::nullopt;
    }
    material.doubleSided = (flags & FLAG_DOUBLE_SIDED) != 0;
    for (size_t i = 0; i < MATERIAL_TEXTURE_COUNT; ++i) {
        material.textures[i] = Guid{get<uint64_t>(in, 80 + i * 16), get<uint64_t>(in, 88 + i * 16)};
    }
    for (size_t i = 160; i < MATERIAL_PAYLOAD_BYTES; ++i) {
        if (in[i] != 0) {
            fail(error, "material payload: the reserved bytes are not zero");
            return std::nullopt;
        }
    }
    return material;
}

Guid modelMaterialGuid(Guid model, uint32_t materialSlot) {
    return Guid::derive(model, "material", materialSlot);
}

Guid modelImageGuid(Guid model, const char *role, uint32_t imageIndex) {
    return Guid::derive(model, std::string("texture.") + role, imageIndex);
}

} // namespace stok
