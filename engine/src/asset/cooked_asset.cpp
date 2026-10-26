#include "stok/asset/cooked_asset.hpp"

#include "asset/asset_log.hpp"
#include "stok/core/profile.hpp"
#include "stok/core/vfs.hpp"

#include <cstring>
#include <format>

namespace stok {

namespace {

constexpr uint8_t MAGIC[4] = {'S', 'T', 'O', 'K'};

void put16(uint8_t *out, uint16_t value) {
    out[0] = static_cast<uint8_t>(value);
    out[1] = static_cast<uint8_t>(value >> 8);
}

void put64(uint8_t *out, uint64_t value) {
    for (int i = 0; i < 8; ++i) {
        out[i] = static_cast<uint8_t>(value >> (8 * i));
    }
}

uint16_t get16(const uint8_t *in) {
    return static_cast<uint16_t>(in[0] | (in[1] << 8));
}

uint64_t get64(const uint8_t *in) {
    uint64_t value = 0;
    for (int i = 0; i < 8; ++i) {
        value |= static_cast<uint64_t>(in[i]) << (8 * i);
    }
    return value;
}

uint16_t typeCode(AssetType type) {
    return static_cast<uint16_t>(static_cast<int>(type) + 1);
}

std::optional<AssetType> typeFromCode(uint16_t code) {
    switch (code) {
    case 1: return AssetType::Model;
    case 2: return AssetType::Texture;
    case 3: return AssetType::Material;
    default: return std::nullopt;
    }
}

bool reject(std::string *error, std::string message) {
    if (error != nullptr) {
        *error = std::move(message);
    }
    return false;
}

} // namespace

uint16_t cookedTypeVersion(AssetType type) {
    return type == AssetType::Model ? 3 : 1; // 2: skin stream, skeleton and clips (Task 7.8b); 3: lightmap UV stream (Task 11.9a)
}

uint16_t cookedImporterVersion(AssetType type) {
    return type == AssetType::Model ? 4 : 1; // 2: the model importer generates missing tangents (Task 5.2); 3: skins and animations (Task 7.8b); 4: lightmap UVs (Task 11.9a)
}

std::string cookedPath(Guid guid) {
    return "cache://cooked/" + guid.toString() + ".stok";
}

std::vector<uint8_t> writeCooked(const CookedHeader &header, std::span<const uint8_t> payload) {
    std::vector<uint8_t> file(COOKED_HEADER_SIZE + payload.size(), 0);
    uint8_t *out = file.data();
    std::memcpy(out, MAGIC, sizeof(MAGIC));
    put16(out + 4, COOKED_FORMAT_VERSION);
    put16(out + 6, typeCode(header.type));
    put16(out + 8, header.typeVersion);
    put16(out + 10, header.importerVersion);
    out[12] = header.quality;
    put64(out + 16, header.guid.high);
    put64(out + 24, header.guid.low);
    put64(out + 32, payload.size());
    put64(out + 40, header.sourceHash);
    if (!payload.empty()) {
        std::memcpy(out + COOKED_HEADER_SIZE, payload.data(), payload.size());
    }
    return file;
}

std::optional<CookedAsset> readCooked(std::span<const uint8_t> data, std::string *error) {
    if (data.size() < COOKED_HEADER_SIZE) {
        reject(error, std::format("cooked file is {} bytes, shorter than the {}-byte header", data.size(), COOKED_HEADER_SIZE));
        return std::nullopt;
    }
    const uint8_t *in = data.data();
    if (std::memcmp(in, MAGIC, sizeof(MAGIC)) != 0) {
        reject(error, "not a cooked asset (wrong magic, expected \"STOK\")");
        return std::nullopt;
    }
    const uint16_t formatVersion = get16(in + 4);
    if (formatVersion != COOKED_FORMAT_VERSION) {
        reject(error, std::format("cooked format version {} is not supported (this engine reads {}); cook the asset again",
                                  formatVersion, COOKED_FORMAT_VERSION));
        return std::nullopt;
    }
    const auto type = typeFromCode(get16(in + 6));
    if (!type) {
        reject(error, std::format("unknown asset type code {}", get16(in + 6)));
        return std::nullopt;
    }
    CookedHeader header;
    header.type = *type;
    header.typeVersion = get16(in + 8);
    header.importerVersion = get16(in + 10);
    header.quality = in[12];
    if (header.typeVersion != cookedTypeVersion(*type)) {
        reject(error, std::format("{} payload version {} is not supported (this engine reads {}); cook the asset again",
                                  assetTypeName(*type), header.typeVersion, cookedTypeVersion(*type)));
        return std::nullopt;
    }
    header.guid = Guid{get64(in + 16), get64(in + 24)};
    if (header.guid.isNull()) {
        reject(error, "cooked file has a null GUID");
        return std::nullopt;
    }
    header.payloadSize = get64(in + 32);
    header.sourceHash = get64(in + 40);
    bool reservedZero = in[13] == 0 && in[14] == 0 && in[15] == 0;
    for (size_t i = 48; i < COOKED_HEADER_SIZE; ++i) {
        reservedZero = reservedZero && in[i] == 0;
    }
    if (!reservedZero) {
        reject(error, "cooked header has non-zero reserved bytes");
        return std::nullopt;
    }
    const uint64_t available = data.size() - COOKED_HEADER_SIZE;
    if (header.payloadSize != available) {
        reject(error, header.payloadSize > available
                          ? std::format("cooked file is truncated: header says {} payload bytes, {} present",
                                        header.payloadSize, available)
                          : std::format("cooked file has {} unexpected bytes after the {}-byte payload",
                                        available - header.payloadSize, header.payloadSize));
        return std::nullopt;
    }
    return CookedAsset{header, data.subspan(COOKED_HEADER_SIZE)};
}

bool writeCookedFile(Vfs &vfs, const CookedHeader &header, std::span<const uint8_t> payload, std::string *error) {
    STOK_PROFILE_ZONE("write cooked");
    const std::vector<uint8_t> file = writeCooked(header, payload);
    const std::string path = cookedPath(header.guid);
    const bool ok = vfs.writeFile(
        path, std::string_view(reinterpret_cast<const char *>(file.data()), file.size()), error);
    if (ok) {
        STOK_LOG_DEBUG(Asset, "wrote {} ({} bytes)", path, file.size());
    }
    return ok;
}

} // namespace stok
