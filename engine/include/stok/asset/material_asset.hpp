#pragma once

#include "stok/core/guid.hpp"
#include "stok/core/export.hpp"

#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <vector>

namespace stok {

// A cooked material (asset type Material): the payload of a `.stok` file (see cooked_asset.hpp). It comes from a `.mat` source file (JSON,
// parsed by the cooker) or from a glTF material (a sub-asset of the model, GUID = Guid::derive(modelGuid, "material", glTF material index)).
// Textures are referenced by GUID; a null GUID means "none". The renderer of Phase 3 uses the base colour (factor and texture), the alpha
// mode "mask" (discard below the cutoff) and double-sidedness; the other fields are stored for the PBR work of Phase 5.
enum class AlphaMode : uint32_t { Opaque = 0, Mask = 1, Blend = 2 };

enum class MaterialTexture : uint32_t { BaseColor = 0, Normal, MetallicRoughness, Occlusion, Emissive, Count_ };
inline constexpr size_t MATERIAL_TEXTURE_COUNT = static_cast<size_t>(MaterialTexture::Count_);

inline constexpr size_t MATERIAL_SHADER_NAME_BYTES = 32;

struct MaterialData {
    std::string shader = "mesh"; // 1..31 characters; names the shader family (only "mesh" exists)
    float baseColorFactor[4] = {1.0f, 1.0f, 1.0f, 1.0f}; // linear
    float emissiveFactor[3] = {0.0f, 0.0f, 0.0f};
    float metallicFactor = 1.0f;
    float roughnessFactor = 1.0f;
    AlphaMode alphaMode = AlphaMode::Opaque;
    float alphaCutoff = 0.5f; // 0..1, used by AlphaMode::Mask
    bool doubleSided = false;
    Guid textures[MATERIAL_TEXTURE_COUNT];

    friend bool operator==(const MaterialData &, const MaterialData &) = default;
};

// Payload layout (typeVersion 1, little-endian, 192 bytes):
//   0    char shader[32]  (NUL padded)
//   32   f32 baseColorFactor[4]
//   48   f32 emissiveFactor[3], f32 alphaCutoff
//   64   f32 metallicFactor, f32 roughnessFactor, u32 alphaMode, u32 flags (bit 0: double sided)
//   80   5 x { u64 guidHigh, u64 guidLow }: baseColor, normal, metallicRoughness, occlusion, emissive
//   160  32 reserved bytes (0)
inline constexpr size_t MATERIAL_PAYLOAD_BYTES = 192;

// Deterministic: the same MaterialData always gives the same bytes.
STOK_API std::vector<uint8_t> writeMaterialPayload(const MaterialData &material);

// Rejects (nullopt and an explanation): a wrong size, an unterminated or empty shader name, an unknown alpha mode or flag bit, a
// non-finite factor, a cutoff outside 0..1, non-zero reserved bytes.
STOK_API std::optional<MaterialData> readMaterialPayload(std::span<const uint8_t> payload, std::string *error);

// The GUIDs a glTF model's sub-assets get (the same function the cooker and the runtime use).
STOK_API Guid modelMaterialGuid(Guid model, uint32_t materialSlot);
// Role "texture.<role>" for an image of the model used as base colour ("color"), normal ("normal"), metallic-roughness ("data"),
// occlusion ("mask") or emissive ("color"); one image used for two roles is cooked twice, once per role.
STOK_API Guid modelImageGuid(Guid model, const char *role, uint32_t imageIndex);

} // namespace stok
