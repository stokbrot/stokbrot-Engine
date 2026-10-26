#define NOMINMAX // DirectXTex pulls in windows.h
#include "importers/texture_importer.hpp"

#include "cooker_log.hpp"
#include "stok/core/profile.hpp"
#include "stok/core/vfs.hpp"

#include <DirectXTex.h>
#include <nlohmann/json.hpp>

#define STB_IMAGE_STATIC // the engine library has its own copy of stb_image: keep this one private to this file
#define STB_IMAGE_IMPLEMENTATION
#include <stb_image.h>

#include <algorithm>
#include <atomic>
#include <bit>
#include <chrono>
#include <cmath>
#include <cstring>
#include <format>
#include <limits>
#include <thread>

namespace stok {

namespace {

using Clock = std::chrono::steady_clock;

double msSince(Clock::time_point start) {
    return std::chrono::duration<double, std::milli>(Clock::now() - start).count();
}

bool fail(std::string *error, std::string message) {
    if (error != nullptr) {
        *error = std::move(message);
    }
    return false;
}

bool hasExtension(std::string_view path, std::string_view extension) {
    if (path.size() < extension.size()) {
        return false;
    }
    const std::string_view tail = path.substr(path.size() - extension.size());
    return std::equal(tail.begin(), tail.end(), extension.begin(), [](char a, char b) {
        return std::tolower(static_cast<unsigned char>(a)) == b;
    });
}

// Frees stb_image's buffer.
struct StbPixels {
    void *data = nullptr;
    ~StbPixels() { stbi_image_free(data); }
};

DXGI_FORMAT compressedFormat(TextureKind kind) {
    switch (kind) {
    case TextureKind::Color: return DXGI_FORMAT_BC7_UNORM_SRGB;
    case TextureKind::Data: return DXGI_FORMAT_BC7_UNORM;
    case TextureKind::Normal: return DXGI_FORMAT_BC5_UNORM;
    case TextureKind::Mask: return DXGI_FORMAT_BC4_UNORM;
    case TextureKind::Hdr: return DXGI_FORMAT_BC6H_UF16;
    }
    return DXGI_FORMAT_UNKNOWN;
}

std::string hresultText(HRESULT result) {
    return std::format("HRESULT 0x{:08X}", static_cast<uint32_t>(result));
}

// PSNR and the largest difference between two decoded images over `channels` channels (of 4 floats or 4 bytes per texel).
struct Difference {
    double sumSquares = 0.0;
    double maxError = 0.0;
    uint64_t samples = 0;
};

void accumulate8(const DirectX::Image &a, const DirectX::Image &b, int channels, Difference *out) {
    for (size_t y = 0; y < a.height; ++y) {
        const uint8_t *pa = a.pixels + y * a.rowPitch;
        const uint8_t *pb = b.pixels + y * b.rowPitch;
        for (size_t x = 0; x < a.width; ++x) {
            for (int c = 0; c < channels; ++c) {
                const double d = static_cast<double>(pa[x * 4 + c]) - static_cast<double>(pb[x * 4 + c]);
                out->sumSquares += d * d;
                out->maxError = std::max(out->maxError, std::fabs(d));
                ++out->samples;
            }
        }
    }
}

void accumulateFloat(const DirectX::Image &a, const DirectX::Image &b, Difference *out) {
    for (size_t y = 0; y < a.height; ++y) {
        const float *pa = reinterpret_cast<const float *>(a.pixels + y * a.rowPitch);
        const float *pb = reinterpret_cast<const float *>(b.pixels + y * b.rowPitch);
        for (size_t x = 0; x < a.width; ++x) {
            for (int c = 0; c < 3; ++c) { // BC6H keeps no alpha
                const double d = static_cast<double>(pa[x * 4 + c]) - static_cast<double>(pb[x * 4 + c]);
                out->sumSquares += d * d;
                out->maxError = std::max(out->maxError, std::fabs(d));
                ++out->samples;
            }
        }
    }
}

} // namespace

const char *textureKindName(TextureKind kind) {
    switch (kind) {
    case TextureKind::Color: return "color";
    case TextureKind::Normal: return "normal";
    case TextureKind::Mask: return "mask";
    case TextureKind::Data: return "data";
    case TextureKind::Hdr: return "hdr";
    }
    return "color";
}

GpuFormat textureKindFormat(TextureKind kind) {
    switch (kind) {
    case TextureKind::Color: return GpuFormat::Bc7Srgb;
    case TextureKind::Normal: return GpuFormat::Bc5Unorm;
    case TextureKind::Mask: return GpuFormat::Bc4Unorm;
    case TextureKind::Data: return GpuFormat::Bc7Unorm;
    case TextureKind::Hdr: return GpuFormat::Bc6hUfloat;
    }
    return GpuFormat::Bc7Srgb;
}

bool TextureImportSettings::parse(std::string_view settingsJson, TextureImportSettings *out, std::string *error) {
    TextureImportSettings settings;
    if (settingsJson.empty()) {
        *out = settings;
        return true;
    }
    const nlohmann::json json = nlohmann::json::parse(settingsJson, nullptr, false);
    if (!json.is_object()) {
        return fail(error, "texture settings are not a JSON object");
    }
    for (const auto &[key, value] : json.items()) {
        if (key == "kind") {
            const std::string text = value.is_string() ? value.get<std::string>() : std::string();
            if (text == "color") {
                settings.kind = TextureKind::Color;
            } else if (text == "normal") {
                settings.kind = TextureKind::Normal;
            } else if (text == "mask") {
                settings.kind = TextureKind::Mask;
            } else if (text == "data") {
                settings.kind = TextureKind::Data;
            } else if (text == "hdr") {
                settings.kind = TextureKind::Hdr;
            } else {
                return fail(error, "texture setting 'kind' must be \"color\", \"normal\", \"mask\", \"data\" or \"hdr\"");
            }
        } else if (key == "mips") {
            if (!value.is_boolean()) {
                return fail(error, "texture setting 'mips' must be true or false");
            }
            settings.mips = value.get<bool>();
        } else if (key == "quality") {
            const std::string text = value.is_string() ? value.get<std::string>() : std::string();
            if (text != "normal" && text != "high") {
                return fail(error, "texture setting 'quality' must be \"normal\" or \"high\"");
            }
            settings.highQuality = text == "high";
        } else {
            return fail(error, std::format("unknown texture setting '{}'", key));
        }
    }
    *out = settings;
    return true;
}

bool importTexture(const Vfs &vfs, std::string_view sourcePath, const TextureImportSettings &settings, bool measureQuality,
                   TextureAssetInfo *info, std::vector<uint8_t> *chain, TextureImportStats *stats, std::string *error) {
    std::string readError;
    const std::optional<std::vector<uint8_t>> bytes = vfs.readFile(sourcePath, &readError);
    if (!bytes) {
        return fail(error, readError);
    }
    return importTextureBytes(*bytes, sourcePath, settings, measureQuality, info, chain, stats, error);
}

bool importTextureBytes(std::span<const uint8_t> bytes, std::string_view sourcePath, const TextureImportSettings &settings,
                        bool measureQuality, TextureAssetInfo *info, std::vector<uint8_t> *chain, TextureImportStats *stats,
                        std::string *error) {
    STOK_PROFILE_ZONE("import texture");
    const auto started = Clock::now();
    TextureImportStats local;

    const bool isHdrFile = hasExtension(sourcePath, ".hdr");
    const TextureKind kind = settings.kind.value_or(isHdrFile ? TextureKind::Hdr : TextureKind::Color);
    if (isHdrFile && kind != TextureKind::Hdr) {
        return fail(error, std::format("{} is a Radiance .hdr file: it needs the texture kind \"hdr\"", sourcePath));
    }
    local.kind = kind;
    local.format = textureKindFormat(kind);

    // decode: 8-bit RGBA, or 32-bit float RGBA for the hdr kind
    const bool floatPixels = kind == TextureKind::Hdr;
    int width = 0, height = 0, components = 0;
    StbPixels pixels;
    {
        STOK_PROFILE_ZONE("texture decode");
        const auto decodeStarted = Clock::now();
        if (floatPixels) {
            pixels.data = stbi_loadf_from_memory(bytes.data(), static_cast<int>(bytes.size()), &width, &height, &components, 4);
        } else {
            pixels.data = stbi_load_from_memory(bytes.data(), static_cast<int>(bytes.size()), &width, &height, &components, 4);
        }
        local.decodeMs = msSince(decodeStarted);
    }
    if (pixels.data == nullptr) {
        return fail(error, std::format("cannot decode {}: {}", sourcePath, stbi_failure_reason()));
    }
    if (width <= 0 || height <= 0 || width > 16384 || height > 16384) {
        return fail(error, std::format("{} is {}x{}: textures must be 1..16384 pixels on each side", sourcePath, width, height));
    }
    local.sourceWidth = static_cast<uint32_t>(width);
    local.sourceHeight = static_cast<uint32_t>(height);

    const DXGI_FORMAT sourceFormat = floatPixels ? DXGI_FORMAT_R32G32B32A32_FLOAT
                                                 : (kind == TextureKind::Color ? DXGI_FORMAT_R8G8B8A8_UNORM_SRGB : DXGI_FORMAT_R8G8B8A8_UNORM);
    const size_t bytesPerPixel = floatPixels ? 16 : 4;
    DirectX::Image source{};
    source.width = static_cast<size_t>(width);
    source.height = static_cast<size_t>(height);
    source.format = sourceFormat;
    source.rowPitch = source.width * bytesPerPixel;
    source.slicePitch = source.rowPitch * source.height;
    source.pixels = static_cast<uint8_t *>(pixels.data);

    // BC works on 4x4 blocks and the GPU wants whole blocks at level 0: resize up to a multiple of 4
    const DirectX::TEX_FILTER_FLAGS srgbFlag = kind == TextureKind::Color ? DirectX::TEX_FILTER_SRGB : DirectX::TEX_FILTER_DEFAULT;
    DirectX::ScratchImage resized;
    const DirectX::Image *base = &source;
    if (width % 4 != 0 || height % 4 != 0) {
        const size_t newWidth = (static_cast<size_t>(width) + 3) & ~size_t(3);
        const size_t newHeight = (static_cast<size_t>(height) + 3) & ~size_t(3);
        // the sizes only grow by up to 3 pixels: cubic keeps detail, and the FANT filter of the mip chain does not support Resize
        const DirectX::TEX_FILTER_FLAGS resizeFilter =
            static_cast<DirectX::TEX_FILTER_FLAGS>(DirectX::TEX_FILTER_CUBIC | DirectX::TEX_FILTER_FORCE_NON_WIC | srgbFlag);
        const HRESULT result = DirectX::Resize(source, newWidth, newHeight, resizeFilter, resized);
        if (FAILED(result)) {
            return fail(error, std::format("cannot resize {}x{} to {}x{}: {}", width, height, newWidth, newHeight, hresultText(result)));
        }
        base = resized.GetImage(0, 0, 0);
        STOK_LOG_INFO(Cooker, "{}: {}x{} is not a multiple of 4, resized to {}x{}", sourcePath, width, height, newWidth, newHeight);
    }
    // fast cook: shrink by powers of two until no side is larger than maxSize, before the mip chain is built (16x less work for 2048 -> 512)
    DirectX::ScratchImage shrunk;
    if (settings.maxSize != 0 && settings.mips && std::max(base->width, base->height) > settings.maxSize) {
        size_t shift = 0;
        while ((std::max(base->width, base->height) >> shift) > settings.maxSize) {
            ++shift;
        }
        const size_t newWidth = std::max<size_t>(4, ((base->width >> shift) + 3) & ~size_t(3));
        const size_t newHeight = std::max<size_t>(4, ((base->height >> shift) + 3) & ~size_t(3));
        const DirectX::TEX_FILTER_FLAGS shrinkFilter =
            static_cast<DirectX::TEX_FILTER_FLAGS>(DirectX::TEX_FILTER_TRIANGLE | DirectX::TEX_FILTER_FORCE_NON_WIC | srgbFlag);
        const HRESULT result = DirectX::Resize(*base, newWidth, newHeight, shrinkFilter, shrunk);
        if (FAILED(result)) {
            return fail(error, std::format("cannot shrink {}x{} to {}x{}: {}", base->width, base->height, newWidth, newHeight, hresultText(result)));
        }
        base = shrunk.GetImage(0, 0, 0);
    }
    local.width = static_cast<uint32_t>(base->width);
    local.height = static_cast<uint32_t>(base->height);

    // mip chain. The box filter (FANT) only exists for power-of-two sizes; every other size takes the triangle filter.
    const bool powerOfTwo = std::has_single_bit(local.width) && std::has_single_bit(local.height);
    const DirectX::TEX_FILTER_FLAGS filter = static_cast<DirectX::TEX_FILTER_FLAGS>(
        (powerOfTwo ? DirectX::TEX_FILTER_FANT : DirectX::TEX_FILTER_TRIANGLE) | DirectX::TEX_FILTER_FORCE_NON_WIC | srgbFlag);
    DirectX::ScratchImage mips;
    {
        STOK_PROFILE_ZONE("texture mips");
        const auto mipStarted = Clock::now();
        const HRESULT result = settings.mips ? DirectX::GenerateMipMaps(*base, filter, 0, mips) : mips.InitializeFromImage(*base);
        local.mipMs = msSince(mipStarted);
        if (FAILED(result)) {
            return fail(error, std::format("cannot build the mip chain of {}: {}", sourcePath, hresultText(result)));
        }
    }
    local.mipLevels = static_cast<uint32_t>(mips.GetMetadata().mipLevels);

    // block compression. DirectXTex's own TEX_COMPRESS_PARALLEL only helps when it was built with OpenMP (the vcpkg binary was not: one
    // 2048x2048 BC7 texture took 100 s), so the levels are cut into bands of whole block rows and the bands are compressed on all cores.
    // Bands start on block boundaries and each is compressed on its own, so the result is identical to one big Compress call.
    std::vector<uint8_t> out;
    const DXGI_FORMAT blockFormat = compressedFormat(kind);
    {
        STOK_PROFILE_ZONE("texture compress");
        const auto compressStarted = Clock::now();
        constexpr size_t BAND_ROWS = 32;
        struct Band {
            DirectX::Image image{};
            DirectX::ScratchImage compressed;
            HRESULT result = S_OK;
            size_t level = 0;
        };
        std::vector<Band> bands;
        for (size_t level = 0; level < mips.GetImageCount(); ++level) {
            const DirectX::Image &image = mips.GetImages()[level];
            for (size_t y = 0; y < image.height; y += BAND_ROWS) {
                Band band;
                band.level = level;
                band.image = image;
                band.image.height = std::min(BAND_ROWS, image.height - y);
                band.image.slicePitch = image.rowPitch * band.image.height;
                band.image.pixels = image.pixels + y * image.rowPitch;
                bands.push_back(std::move(band));
            }
        }
        const DirectX::TEX_COMPRESS_FLAGS flags =
            (kind == TextureKind::Color || kind == TextureKind::Data) && !settings.highQuality ? DirectX::TEX_COMPRESS_BC7_QUICK : DirectX::TEX_COMPRESS_DEFAULT;
        std::atomic<size_t> next{0};
        const auto work = [&] {
            for (size_t i = next++; i < bands.size(); i = next++) {
                Band &band = bands[i];
                band.result = DirectX::Compress(band.image, blockFormat, flags, DirectX::TEX_THRESHOLD_DEFAULT, band.compressed);
            }
        };
        const size_t wanted = settings.threads != 0 ? settings.threads : std::max(1u, std::thread::hardware_concurrency());
        const size_t threadCount = std::max<size_t>(1, std::min<size_t>(wanted, bands.size()));
        {
            std::vector<std::jthread> threads;
            for (size_t t = 1; t < threadCount; ++t) {
                threads.emplace_back(work);
            }
            work();
        }
        local.compressMs = msSince(compressStarted);

        std::vector<uint64_t> levelBytes(mips.GetImageCount(), 0); // indexed by the level of the full chain
        for (const Band &band : bands) {
            if (FAILED(band.result)) {
                return fail(error, std::format("cannot compress {} to {}: {}", sourcePath, gpuFormatName(local.format), hresultText(band.result)));
            }
            const DirectX::Image &part = band.compressed.GetImages()[0];
            out.insert(out.end(), part.pixels, part.pixels + part.slicePitch);
            levelBytes[band.level] += part.slicePitch;
        }
        for (size_t level = 0; level < levelBytes.size(); ++level) {
            const DirectX::Image &image = mips.GetImages()[level];
            const uint64_t expected = gpuImageLevelBytes(local.format, static_cast<uint32_t>(image.width), static_cast<uint32_t>(image.height));
            if (levelBytes[level] != expected) {
                return fail(error, std::format("level {} of {} is {} bytes, expected {}", level, sourcePath, levelBytes[level], expected));
            }
        }
    }
    local.chainBytes = out.size();

    if (measureQuality) {
        STOK_PROFILE_ZONE("texture quality");
        const DXGI_FORMAT decodeFormat = floatPixels ? DXGI_FORMAT_R32G32B32A32_FLOAT
                                                     : (kind == TextureKind::Color ? DXGI_FORMAT_R8G8B8A8_UNORM_SRGB : DXGI_FORMAT_R8G8B8A8_UNORM);
        DirectX::Image level0{};
        level0.width = base->width;
        level0.height = base->height;
        level0.format = blockFormat;
        DirectX::ComputePitch(blockFormat, level0.width, level0.height, level0.rowPitch, level0.slicePitch);
        level0.pixels = out.data();
        DirectX::ScratchImage decoded;
        const HRESULT result = DirectX::Decompress(level0, decodeFormat, decoded);
        if (FAILED(result)) {
            return fail(error, std::format("cannot decompress {} to measure it: {}", sourcePath, hresultText(result)));
        }
        Difference difference;
        double peak = 255.0;
        if (floatPixels) {
            accumulateFloat(*base, *decoded.GetImage(0, 0, 0), &difference);
            peak = 0.0;
            for (size_t y = 0; y < base->height; ++y) {
                const float *row = reinterpret_cast<const float *>(base->pixels + y * base->rowPitch);
                for (size_t i = 0; i < base->width * 4; ++i) {
                    peak = std::max(peak, static_cast<double>(row[i]));
                }
            }
        } else {
            const int channels = kind == TextureKind::Normal ? 2 : (kind == TextureKind::Mask ? 1 : 4);
            accumulate8(*base, *decoded.GetImage(0, 0, 0), channels, &difference);
        }
        const double mse = difference.samples != 0 ? difference.sumSquares / static_cast<double>(difference.samples) : 0.0;
        local.psnrDb = mse > 0.0 && peak > 0.0 ? 10.0 * std::log10(peak * peak / mse) : std::numeric_limits<double>::infinity();
        local.maxError = difference.maxError;
        local.measured = true;
    }

    *info = TextureAssetInfo{local.width, local.height, local.mipLevels, local.format};
    *chain = std::move(out);
    local.importMs = msSince(started);
    if (stats != nullptr) {
        *stats = local;
    }
    STOK_LOG_INFO(Cooker, "imported {}: {}x{} {} {} level(s), {} bytes (decode {:.1f} ms, mips {:.1f} ms, compress {:.1f} ms)", sourcePath,
                  local.width, local.height, gpuFormatName(local.format), local.mipLevels, local.chainBytes, local.decodeMs, local.mipMs,
                  local.compressMs);
    return true;
}

} // namespace stok
