#include "stok/asset/texture_asset.hpp"

#include "stok/core/assert.hpp"
#include "stok/core/profile.hpp"
#include "stok/gpu/gpu_device.hpp"

#include <bit>
#include <cstring>
#include <format>

namespace stok {

static_assert(std::endian::native == std::endian::little, "the cooked texture payload is written as raw little-endian memory");

namespace {

constexpr GpuFormat FORMATS[] = {GpuFormat::Bc1Unorm, GpuFormat::Bc1Srgb, GpuFormat::Bc3Unorm,   GpuFormat::Bc3Srgb, GpuFormat::Bc4Unorm,
                                 GpuFormat::Bc5Unorm, GpuFormat::Bc6hUfloat, GpuFormat::Bc7Unorm, GpuFormat::Bc7Srgb};

bool fail(std::string *error, std::string message) {
    if (error != nullptr) {
        *error = std::move(message);
    }
    return false;
}

} // namespace

uint32_t textureFormatCode(GpuFormat format) {
    for (size_t i = 0; i < std::size(FORMATS); ++i) {
        if (FORMATS[i] == format) {
            return static_cast<uint32_t>(i + 1);
        }
    }
    return 0;
}

std::optional<GpuFormat> textureFormatFromCode(uint32_t code) {
    if (code == 0 || code > std::size(FORMATS)) {
        return std::nullopt;
    }
    return FORMATS[code - 1];
}

std::vector<uint8_t> writeTexturePayload(const TextureAssetInfo &info, std::span<const uint8_t> chain) {
    STOK_PROFILE_ZONE("asset writeTexturePayload");
    STOK_ASSERT(textureFormatCode(info.format) != 0, "texture payloads hold BC formats only");
    STOK_ASSERT(chain.size() == gpuImageChainBytes(info.format, info.width, info.height, info.mipLevels),
                "the chain is {} bytes, {}x{} {} with {} levels needs {}", chain.size(), info.width, info.height,
                gpuFormatName(info.format), info.mipLevels, gpuImageChainBytes(info.format, info.width, info.height, info.mipLevels));
    std::vector<uint8_t> out(TEXTURE_PAYLOAD_HEADER_SIZE + chain.size(), 0);
    const uint32_t header[4] = {info.width, info.height, info.mipLevels, textureFormatCode(info.format)};
    std::memcpy(out.data(), header, sizeof(header));
    if (!chain.empty()) {
        std::memcpy(out.data() + TEXTURE_PAYLOAD_HEADER_SIZE, chain.data(), chain.size());
    }
    return out;
}

std::optional<TexturePayload> readTexturePayload(std::span<const uint8_t> payload, std::string *error) {
    STOK_PROFILE_ZONE("asset readTexturePayload");
    if (payload.size() < TEXTURE_PAYLOAD_HEADER_SIZE) {
        fail(error, std::format("texture payload is {} bytes, shorter than its {} byte header", payload.size(), TEXTURE_PAYLOAD_HEADER_SIZE));
        return std::nullopt;
    }
    uint32_t header[4];
    std::memcpy(header, payload.data(), sizeof(header));
    for (size_t i = sizeof(header); i < TEXTURE_PAYLOAD_HEADER_SIZE; ++i) {
        if (payload[i] != 0) {
            fail(error, "texture payload: the reserved header bytes are not zero");
            return std::nullopt;
        }
    }
    const std::optional<GpuFormat> format = textureFormatFromCode(header[3]);
    if (!format) {
        fail(error, std::format("texture payload: unknown format code {}", header[3]));
        return std::nullopt;
    }
    const uint32_t width = header[0], height = header[1], levels = header[2];
    if (width == 0 || height == 0 || width % 4 != 0 || height % 4 != 0 || width > 16384 || height > 16384) {
        fail(error, std::format("texture payload: size {}x{} is not a multiple of 4 in 4..16384", width, height));
        return std::nullopt;
    }
    if (levels == 0 || levels > GpuDevice::mipLevelCount(width, height)) {
        fail(error, std::format("texture payload: {} mip levels do not fit {}x{}", levels, width, height));
        return std::nullopt;
    }
    const uint64_t chainBytes = gpuImageChainBytes(*format, width, height, levels);
    if (payload.size() - TEXTURE_PAYLOAD_HEADER_SIZE != chainBytes) {
        fail(error, std::format("texture payload: {}x{} {} with {} levels needs {} bytes of texels, the file has {}", width, height,
                                gpuFormatName(*format), levels, chainBytes, payload.size() - TEXTURE_PAYLOAD_HEADER_SIZE));
        return std::nullopt;
    }
    TexturePayload result;
    result.info = {width, height, levels, *format};
    result.chain = payload.subspan(TEXTURE_PAYLOAD_HEADER_SIZE);
    return result;
}

} // namespace stok
