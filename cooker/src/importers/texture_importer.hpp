#pragma once

#include "stok/asset/texture_asset.hpp"

#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace stok {

class Vfs;

// The texture importer (stb_image decoding, DirectXTex mips and block compression). This code lives in the cooker side only: no engine
// or player target links it (a ctest check enforces that).
//
// Settings (the "settings" object of the texture's .meta; every key is optional):
//   "kind":    "color" (default; sRGB, BC7), "normal" (linear, BC5: red and green), "mask" (linear single channel, BC4: red),
//              "data" (linear four channels, BC7: e.g. glTF metallic-roughness), "hdr" (linear float, BC6H; the default for .hdr files)
//   "mips":    true (default) = a full mip chain; false = level 0 only
//   "quality": "normal" (default) or "high" (BC7 only: "normal" skips the slowest block modes and is far quicker; "high" searches them all,
//              minutes for one 2048x2048 texture)
enum class TextureKind { Color, Normal, Mask, Data, Hdr };
const char *textureKindName(TextureKind kind);

struct TextureImportSettings {
    std::optional<TextureKind> kind;
    bool mips = true;
    bool highQuality = false;
    // Not from the .meta; set by the cook (fast editor cook): the largest side of level 0 in pixels (0 = no limit). A larger picture is shrunk by
    // powers of two BEFORE the mip chain is built (2048 -> 512 is 16x less BC7 work); a side stays a multiple of 4.
    uint32_t maxSize = 0;
    // Not from the .meta: threads for block compression (0 = all cores). The cook runs several textures at once and gives each one thread.
    uint32_t threads = 0;

    // `settingsJson` is the compact JSON object from AssetRecord::settings ("" or "{}" gives the defaults).
    static bool parse(std::string_view settingsJson, TextureImportSettings *out, std::string *error);
};

// The GPU format a kind is cooked to.
GpuFormat textureKindFormat(TextureKind kind);

struct TextureImportStats {
    TextureKind kind = TextureKind::Color;
    uint32_t sourceWidth = 0;
    uint32_t sourceHeight = 0;
    uint32_t width = 0; // cooked: rounded up to a multiple of 4 (the source is resized when it is not one)
    uint32_t height = 0;
    uint32_t mipLevels = 0;
    GpuFormat format = GpuFormat::Bc7Srgb;
    uint64_t chainBytes = 0;
    double decodeMs = 0.0;
    double mipMs = 0.0;
    double compressMs = 0.0;
    double importMs = 0.0;
    // Decode-back error of level 0 (the compressed texture decompressed and compared with the image that went in), over the channels
    // the format keeps. Only filled when `measureQuality` is on.
    bool measured = false;
    double psnrDb = 0.0;      // 8-bit kinds: against 255; hdr: against the largest source value; infinity for an exact copy
    double maxError = 0.0;    // largest single-channel difference: 0..255 for 8-bit kinds, in source units for hdr
};

// Same, for an image that is already in memory (an image embedded in a glTF). `name` is only used in messages (and its extension
// ".hdr" selects the hdr kind by default).
bool importTextureBytes(std::span<const uint8_t> bytes, std::string_view name, const TextureImportSettings &settings, bool measureQuality,
                        TextureAssetInfo *info, std::vector<uint8_t> *chain, TextureImportStats *stats, std::string *error);

// Reads the image at `sourcePath` (a virtual path; png, jpg, tga, hdr) through `vfs`, builds the mip chain and compresses it. Deterministic:
// the same source and settings give identical bytes. False and an explanation on any problem (unreadable or undecodable image, an .hdr
// file with an 8-bit kind, a size DirectXTex or the GPU cannot take).
bool importTexture(const Vfs &vfs, std::string_view sourcePath, const TextureImportSettings &settings, bool measureQuality,
                   TextureAssetInfo *info, std::vector<uint8_t> *chain, TextureImportStats *stats, std::string *error);

} // namespace stok
