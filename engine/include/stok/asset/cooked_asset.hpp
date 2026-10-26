#pragma once

#include "stok/asset/asset_database.hpp"
#include "stok/core/guid.hpp"
#include "stok/core/export.hpp"

#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <vector>

namespace stok {

class Vfs;

// The cooked `.stok` container: a fixed 64-byte header followed by the payload. All integers are little-endian.
//
//   offset size field
//        0    4 magic "STOK"
//        4    2 formatVersion     the layout of this header (COOKED_FORMAT_VERSION)
//        6    2 assetType         1 model, 2 texture, 3 material
//        8    2 typeVersion       the layout of the payload for that type (cookedTypeVersion)
//       10    2 importerVersion   which importer build wrote it; a newer importer makes the file stale (cookedImporterVersion)
//       12    1 quality           0 full, 1 fast (an editor cook: textures capped in size; a full cook replaces it, see AssetDatabase::needsCook)
//       13    3 reserved          0
//       16    8 guid high
//       24    8 guid low
//       32    8 payloadSize       the file is exactly 64 + payloadSize bytes
//       40    8 sourceHash        AssetRecord::hash of the source + settings this file was cooked from
//       48   16 reserved          0
//
// The payload starts at byte 64, so it is 16-byte aligned relative to the start of the file (and in memory, if the
// file buffer is). Cooked files live at cache://cooked/<guid>.stok and are never committed.
inline constexpr uint16_t COOKED_FORMAT_VERSION = 1;
inline constexpr size_t COOKED_HEADER_SIZE = 64;
inline constexpr size_t COOKED_PAYLOAD_ALIGNMENT = 16;
inline constexpr uint8_t COOK_QUALITY_FULL = 0;
inline constexpr uint8_t COOK_QUALITY_FAST = 1;

// The payload layout version of a type, and the version of the importer that writes it. Both start at 1 and are
// raised by the task that changes a payload layout or an importer's output (3.3a for models, 3.4b for textures, ...).
STOK_API uint16_t cookedTypeVersion(AssetType type);
STOK_API uint16_t cookedImporterVersion(AssetType type);

struct CookedHeader {
    AssetType type = AssetType::Texture;
    uint16_t typeVersion = 0;
    uint16_t importerVersion = 0;
    uint8_t quality = 0; // 0 full, 1 fast (COOK_QUALITY_FAST)
    Guid guid;
    uint64_t payloadSize = 0; // filled in by readCooked; writeCooked uses the payload's own size
    uint64_t sourceHash = 0;
};

// A parsed file. `payload` points into the buffer given to readCooked, which must outlive it.
struct CookedAsset {
    CookedHeader header;
    std::span<const uint8_t> payload;
};

// "cache://cooked/<guid>.stok"
STOK_API std::string cookedPath(Guid guid);

// Serializes header + payload. Only `type`, `guid`, `sourceHash`, `quality` and the two versions of `header` are used.
STOK_API std::vector<uint8_t> writeCooked(const CookedHeader &header, std::span<const uint8_t> payload);

// Checks and parses a whole file. Rejects (nullopt, message in `error`): a short or truncated file, extra bytes after
// the payload, a wrong magic, a formatVersion or typeVersion other than the current one ("cook it again"), an unknown
// asset type, a null GUID and non-zero reserved bytes. importerVersion is NOT checked here (see AssetDatabase::needsCook).
STOK_API std::optional<CookedAsset> readCooked(std::span<const uint8_t> data, std::string *error);

// Writes header + payload to cookedPath(header.guid) through the VFS (the cache scheme needs a writable mount).
STOK_API bool writeCookedFile(Vfs &vfs, const CookedHeader &header, std::span<const uint8_t> payload, std::string *error);

} // namespace stok
