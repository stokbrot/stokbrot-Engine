#pragma once

#include "stok/core/export.hpp"
#include "stok/core/vfs.hpp"

#include <cstdint>
#include <filesystem>
#include <fstream>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <vector>

// The .stokpak archive (Task 12.1a, decision 112): many virtual files in one read-only file, uncompressed.
//
//   header (48 bytes, little endian): "STOKPAK\0", u32 version (1), u32 entry count, u64 index offset,
//                                      u64 index size, u64 xxh64 of the index, u64 total file size
//   data:  every file at a 16-byte aligned offset
//   index: per entry u16 path length, the path ("project/scenes/main.scene": scheme/relative), u64 offset,
//          u64 size, u64 xxh64 of the data
//
// A pak holds files of any scheme (project, cache, engine), so one archive can carry a whole game. open()
// validates the header, the index hash and every entry's bounds; read() can verify the data hash.

namespace stok {

inline constexpr uint32_t PAK_VERSION = 1;

struct PakEntry {
    uint64_t offset = 0;
    uint64_t size = 0;
    uint64_t hash = 0;
};

class STOK_API PakWriter {
  public:
    PakWriter();
    ~PakWriter();
    PakWriter(const PakWriter &) = delete;
    PakWriter &operator=(const PakWriter &) = delete;

    // Starts a new archive (written to `path` + ".tmp" and renamed by finish()).
    bool begin(const std::filesystem::path &path, std::string *error);
    // `virtualPath` is "scheme://relative"; a path may be added once.
    bool add(std::string_view virtualPath, const void *data, size_t size, std::string *error);
    bool addFile(std::string_view virtualPath, const std::filesystem::path &file, std::string *error);
    // Writes the index and the header and moves the file into place.
    bool finish(std::string *error);
    size_t entryCount() const { return index_.size(); }
    uint64_t bytesWritten() const { return position_; }

  private:
    std::filesystem::path path_;
    std::ofstream out_;
    std::map<std::string, PakEntry> index_;
    uint64_t position_ = 0;
    bool open_ = false;
};

class STOK_API PakReader {
  public:
    // nullptr and an error message if the file is missing, truncated or corrupt.
    static std::unique_ptr<PakReader> open(const std::filesystem::path &path, std::string *error);

    const std::filesystem::path &path() const { return path_; }
    size_t entryCount() const { return entries_.size(); }
    uint64_t totalBytes() const { return fileSize_; }
    const std::set<std::string> &schemes() const { return schemes_; }

    std::optional<PakEntry> find(std::string_view scheme, std::string_view relative) const;
    bool isDirectory(std::string_view scheme, std::string_view relative) const; // some entry lies below it ("" = the scheme's root)
    // The direct children of a directory, sorted.
    std::vector<VfsEntry> list(std::string_view scheme, std::string_view relative) const;
    // Reads an entry; with `verify` the xxh64 of the data must match the index (a mismatch sets *hashFailed).
    std::optional<std::vector<uint8_t>> read(std::string_view scheme, std::string_view relative, bool verify, bool *hashFailed,
                                             std::string *error) const;

  private:
    PakReader() = default;
    std::filesystem::path path_;
    uint64_t fileSize_ = 0;
    std::map<std::string, PakEntry, std::less<>> entries_; // "scheme/relative"
    std::set<std::string> schemes_;
    mutable std::mutex mutex_;
    mutable std::ifstream file_;
};

} // namespace stok
