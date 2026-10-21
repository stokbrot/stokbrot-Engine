#pragma once

#include "stok/core/export.hpp"
#include "stok/gpu/gpu_resources.hpp"

#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <vector>

namespace stok {

// A cooked texture (asset type Texture): what the texture importer produces and the runtime uploads. It is the payload of a `.stok` file
// (see cooked_asset.hpp). The image is always block-compressed (BC1..BC7, the importer picks by the `.meta` setting "kind") and the
// mip chain is precomputed, so loading is a read and one GPU upload (GpuDevice::uploadMipChain).
//
// Payload layout (typeVersion 1, little-endian):
//   0   header, 64 bytes: u32 width, height, mipLevels, formatCode, 48 reserved bytes (0)
//   64  the mip chain: level 0 first, each level tightly packed in whole 4x4 blocks (gpuImageChainBytes(format, width, height, mipLevels))
// formatCode: 1 bc1_unorm, 2 bc1_srgb, 3 bc3_unorm, 4 bc3_srgb, 5 bc4_unorm, 6 bc5_unorm, 7 bc6h_ufloat, 8 bc7_unorm, 9 bc7_srgb.
inline constexpr size_t TEXTURE_PAYLOAD_HEADER_SIZE = 64;

struct TextureAssetInfo {
    uint32_t width = 0; // of level 0: a multiple of 4
    uint32_t height = 0;
    uint32_t mipLevels = 0;
    GpuFormat format = GpuFormat::Bc7Srgb;
};

// The stable on-disk code of a compressed format (0 for a format that cannot be cooked) and back.
STOK_API uint32_t textureFormatCode(GpuFormat format);
STOK_API std::optional<GpuFormat> textureFormatFromCode(uint32_t code);

// Header + chain. The chain must be exactly gpuImageChainBytes(...) long. Deterministic.
STOK_API std::vector<uint8_t> writeTexturePayload(const TextureAssetInfo &info, std::span<const uint8_t> chain);

// A parsed payload; `chain` points into the buffer given to readTexturePayload, which must outlive it.
struct TexturePayload {
    TextureAssetInfo info;
    std::span<const uint8_t> chain;
};

// Validates everything an upload would rely on: the size, a known compressed format, width and height that are multiples of 4, a level count
// in 1..mipLevelCount, the chain size, zero reserved bytes.
STOK_API std::optional<TexturePayload> readTexturePayload(std::span<const uint8_t> payload, std::string *error);

} // namespace stok
