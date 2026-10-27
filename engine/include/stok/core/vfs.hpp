#pragma once

#include "stok/core/export.hpp"

#include <atomic>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

// Virtual file system: code never uses real disk paths, only `scheme://relative/path`.
//
//   engine://config/engine.cfg      engine-owned data
//   project://scenes/main.scene     the open project
//   user://user.cfg                 settings and saves of the current user
//   cache://meshes/a.stok           cooked data, never committed
//
// A scheme can have several mounts (folders). Reads try the mounts from the highest priority down
// (equal priority: the one mounted last first); writes go to the highest-priority writable mount.
// Archive mounts (.stokpak, Task 12.1a) work behind the same interface, read-only.
//
// Paths are strictly validated: forward slashes only; no empty, "." or ".." segments; no absolute
// parts; no ':' or backslash; no control characters; no segment ending in '.' or ' ' (Windows
// ignores those, so "a." would alias "a"); no Windows device names (con, nul, com1, ...).
// A symlink or junction inside a mount that points outside it is refused.
// All functions are thread-safe.

namespace stok {

class PakReader;

struct VfsPath {
    std::string scheme;   // "engine", "project", "user" or "cache"
    std::string relative; // "config/engine.cfg"; empty for the root of the scheme
};

// Parses and validates `scheme://relative`. A single trailing '/' is allowed (directories).
STOK_API std::optional<VfsPath> parseVfsPath(std::string_view text, std::string *error);

struct VfsEntry {
    std::string name;
    bool isDirectory = false;
};

struct VfsStats {
    int64_t reads = 0;
    int64_t writes = 0;
    int64_t bytesRead = 0;
    int64_t bytesWritten = 0;
    int64_t misses = 0;   // lookups that found nothing (a missing optional file is normal)
    int64_t failures = 0; // rejected paths, refused writes, I/O errors, nothing mounted
    int64_t archiveMounts = 0;       // .stokpak files mounted (Task 12.1a)
    int64_t archiveReads = 0;        //   files read out of an archive (also counted in `reads`)
    int64_t archiveBytesRead = 0;
    int64_t archiveHashFailures = 0; //   reads refused because the data did not match its hash
};

class STOK_API Vfs {
  public:
    Vfs();
    ~Vfs();
    Vfs(const Vfs &) = delete;
    Vfs &operator=(const Vfs &) = delete;

    // Mounts a folder. A writable mount creates the folder if it is missing; a read-only mount
    // requires it to exist. Mounting the same folder twice for a scheme is an error.
    bool mountFolder(std::string_view scheme, const std::filesystem::path &folder, int priority,
                     bool writable, std::string *error);
    bool unmountFolder(std::string_view scheme, const std::filesystem::path &folder);
    // Mounts a .stokpak read-only for every scheme it holds (Task 12.1a). At equal priority a folder wins
    // over an archive (a loose file patches the game); between archives the one mounted last wins.
    // Files inside an archive have no disk path: resolveToDisk fails for them.
    bool mountArchive(const std::filesystem::path &pak, int priority, std::string *error);
    bool isMounted(std::string_view scheme) const;

    bool exists(std::string_view path) const; // a file or a directory
    std::optional<std::vector<uint8_t>> readFile(std::string_view path, std::string *error) const;
    std::optional<std::string> readText(std::string_view path, std::string *error) const;
    // Creates missing folders; replaces the file atomically (temp file + rename).
    bool writeFile(std::string_view path, std::string_view data, std::string *error);
    // Merged over all mounts of the scheme, sorted by name; `name` has no slashes.
    std::optional<std::vector<VfsEntry>> listDirectory(std::string_view path, std::string *error) const;

    // The real path behind a virtual path, for code that must hand a path to another library (the
    // log file, stats output) or for tools. Reading: the mount that has the file. Writing: the
    // path inside the writable mount that a write would use (it need not exist yet).
    std::optional<std::filesystem::path> resolveToDisk(std::string_view path, bool forWrite,
                                                       std::string *error) const;

    VfsStats stats() const;

  private:
    struct Mount {
        std::string scheme;
        std::filesystem::path root; // canonical
        int priority = 0;
        bool writable = false;
        uint64_t order = 0; // mount sequence number, breaks priority ties
        std::shared_ptr<PakReader> pak; // set for an archive mount (root is then the archive file)
    };
    struct Located {
        std::filesystem::path disk;     // the file or folder, unless it is inside an archive
        std::shared_ptr<PakReader> pak; // the archive that has it
    };
    std::vector<Mount> mountsFor(const std::string &scheme) const; // sorted: first to try first
    std::optional<Located> locate(const VfsPath &path, std::string *error) const;
    bool fail(std::string *error, const std::string &message) const;

    mutable std::mutex mutex_;
    std::vector<Mount> mounts_;
    uint64_t nextOrder_ = 0;

    mutable std::atomic<int64_t> reads_{0}, writes_{0}, bytesRead_{0}, bytesWritten_{0}, misses_{0}, failures_{0};
    mutable std::atomic<int64_t> archiveMounts_{0}, archiveReads_{0}, archiveBytesRead_{0}, archiveHashFailures_{0};
};

} // namespace stok
