#include "stok/core/pak.hpp"

#include "stok/core/log.hpp"
#include "stok/core/profile.hpp"

#include <xxhash.h>

#include <algorithm>
#include <cstring>

namespace stok {

namespace fs = std::filesystem;

namespace {

constexpr char MAGIC[8] = {'S', 'T', 'O', 'K', 'P', 'A', 'K', 0};
constexpr uint64_t HEADER_SIZE = 48;
constexpr uint64_t ALIGNMENT = 16;

void putN(std::vector<uint8_t> &out, uint64_t v, int bytes) {
    for (int i = 0; i < bytes; ++i) {
        out.push_back(static_cast<uint8_t>(v >> (8 * i)));
    }
}
uint64_t getN(const uint8_t *p, int bytes) {
    uint64_t v = 0;
    for (int i = 0; i < bytes; ++i) {
        v |= static_cast<uint64_t>(p[i]) << (8 * i);
    }
    return v;
}

std::string keyOf(std::string_view scheme, std::string_view relative) {
    std::string key(scheme);
    if (!relative.empty()) {
        key += '/';
        key += relative;
    }
    return key;
}

bool fail(std::string *error, const std::string &message) {
    if (error) {
        *error = message;
    }
    return false;
}

fs::path temporaryOf(const fs::path &path) {
    return fs::path(path).concat(".tmp");
}

} // namespace

PakWriter::PakWriter() = default;

PakWriter::~PakWriter() {
    if (open_) {
        out_.close();
        std::error_code ec;
        fs::remove(temporaryOf(path_), ec); // never finished: no half archive stays behind
    }
}

bool PakWriter::begin(const fs::path &path, std::string *error) {
    if (open_) {
        return fail(error, "pak writer: begin() called twice");
    }
    path_ = path;
    std::error_code ec;
    if (path.has_parent_path()) {
        fs::create_directories(path.parent_path(), ec);
    }
    out_.open(temporaryOf(path), std::ios::binary | std::ios::trunc);
    if (!out_) {
        return fail(error, "cannot create " + temporaryOf(path).string());
    }
    const char zeros[HEADER_SIZE] = {};
    out_.write(zeros, HEADER_SIZE);
    position_ = HEADER_SIZE;
    index_.clear();
    open_ = true;
    return true;
}

bool PakWriter::add(std::string_view virtualPath, const void *data, size_t size, std::string *error) {
    if (!open_) {
        return fail(error, "pak writer: add() before begin()");
    }
    std::string parseError;
    const auto parsed = parseVfsPath(virtualPath, &parseError);
    if (!parsed) {
        return fail(error, parseError);
    }
    if (parsed->relative.empty()) {
        return fail(error, "pak: '" + std::string(virtualPath) + "' names a mount root, not a file");
    }
    const std::string key = keyOf(parsed->scheme, parsed->relative);
    if (key.size() > 0xFFFF) {
        return fail(error, "pak: path too long: " + key);
    }
    if (index_.count(key)) {
        return fail(error, "pak: duplicate entry " + key);
    }
    const uint64_t padding = (ALIGNMENT - position_ % ALIGNMENT) % ALIGNMENT;
    const char zeros[ALIGNMENT] = {};
    out_.write(zeros, static_cast<std::streamsize>(padding));
    position_ += padding;
    out_.write(static_cast<const char *>(data), static_cast<std::streamsize>(size));
    if (!out_) {
        return fail(error, "pak: write failed at " + key);
    }
    index_[key] = {position_, size, XXH64(data, size, 0)};
    position_ += size;
    return true;
}

bool PakWriter::addFile(std::string_view virtualPath, const fs::path &file, std::string *error) {
    std::ifstream in(file, std::ios::binary | std::ios::ate);
    if (!in) {
        return fail(error, "pak: cannot read " + file.string());
    }
    std::vector<char> data(static_cast<size_t>(in.tellg()));
    in.seekg(0);
    in.read(data.data(), static_cast<std::streamsize>(data.size()));
    if (static_cast<size_t>(in.gcount()) != data.size()) {
        return fail(error, "pak: failed reading " + file.string());
    }
    return add(virtualPath, data.data(), data.size(), error);
}

bool PakWriter::finish(std::string *error) {
    STOK_PROFILE_ZONE("PakWriter::finish");
    if (!open_) {
        return fail(error, "pak writer: finish() before begin()");
    }
    const uint64_t padding = (ALIGNMENT - position_ % ALIGNMENT) % ALIGNMENT;
    const char zeros[ALIGNMENT] = {};
    out_.write(zeros, static_cast<std::streamsize>(padding));
    position_ += padding;
    const uint64_t indexOffset = position_;

    std::vector<uint8_t> index;
    for (const auto &[key, entry] : index_) {
        putN(index, key.size(), 2);
        index.insert(index.end(), key.begin(), key.end());
        putN(index, entry.offset, 8);
        putN(index, entry.size, 8);
        putN(index, entry.hash, 8);
    }
    out_.write(reinterpret_cast<const char *>(index.data()), static_cast<std::streamsize>(index.size()));
    const uint64_t total = indexOffset + index.size();

    std::vector<uint8_t> header(MAGIC, MAGIC + 8);
    putN(header, PAK_VERSION, 4);
    putN(header, index_.size(), 4);
    putN(header, indexOffset, 8);
    putN(header, index.size(), 8);
    putN(header, XXH64(index.data(), index.size(), 0), 8);
    putN(header, total, 8);
    out_.seekp(0);
    out_.write(reinterpret_cast<const char *>(header.data()), static_cast<std::streamsize>(header.size()));
    out_.flush();
    if (!out_) {
        return fail(error, "pak: write failed while finishing " + path_.string());
    }
    out_.close();
    open_ = false;
    std::error_code ec;
    fs::remove(path_, ec); // rename does not replace on every platform
    fs::rename(temporaryOf(path_), path_, ec);
    if (ec) {
        return fail(error, "pak: cannot move the archive into place: " + ec.message());
    }
    return true;
}

std::unique_ptr<PakReader> PakReader::open(const fs::path &path, std::string *error) {
    STOK_PROFILE_ZONE("PakReader::open");
    std::unique_ptr<PakReader> pak(new PakReader());
    pak->path_ = path;
    pak->file_.open(path, std::ios::binary);
    if (!pak->file_) {
        fail(error, "cannot open " + path.string());
        return nullptr;
    }
    std::error_code ec;
    pak->fileSize_ = fs::file_size(path, ec);
    if (ec || pak->fileSize_ < HEADER_SIZE) {
        fail(error, path.string() + " is too small to be a .stokpak");
        return nullptr;
    }
    uint8_t header[HEADER_SIZE];
    pak->file_.read(reinterpret_cast<char *>(header), HEADER_SIZE);
    if (!pak->file_ || std::memcmp(header, MAGIC, 8) != 0) {
        fail(error, path.string() + " is not a .stokpak (bad magic)");
        return nullptr;
    }
    const uint32_t version = static_cast<uint32_t>(getN(header + 8, 4));
    if (version != PAK_VERSION) {
        fail(error, path.string() + ": unsupported pak version " + std::to_string(version) + " (this engine reads " + std::to_string(PAK_VERSION) + ")");
        return nullptr;
    }
    const uint32_t count = static_cast<uint32_t>(getN(header + 12, 4));
    const uint64_t indexOffset = getN(header + 16, 8);
    const uint64_t indexSize = getN(header + 24, 8);
    const uint64_t indexHash = getN(header + 32, 8);
    const uint64_t declaredSize = getN(header + 40, 8);
    if (declaredSize != pak->fileSize_) {
        fail(error, path.string() + " is truncated or has trailing data (header says " + std::to_string(declaredSize) + " bytes, file has " +
                        std::to_string(pak->fileSize_) + ")");
        return nullptr;
    }
    if (indexOffset < HEADER_SIZE || indexOffset > pak->fileSize_ || indexSize != pak->fileSize_ - indexOffset) {
        fail(error, path.string() + ": the index lies outside the file");
        return nullptr;
    }
    std::vector<uint8_t> index(static_cast<size_t>(indexSize));
    pak->file_.seekg(static_cast<std::streamoff>(indexOffset));
    pak->file_.read(reinterpret_cast<char *>(index.data()), static_cast<std::streamsize>(index.size()));
    if (!pak->file_ || XXH64(index.data(), index.size(), 0) != indexHash) {
        fail(error, path.string() + ": the index is corrupt (hash mismatch)");
        return nullptr;
    }
    size_t at = 0;
    for (uint32_t i = 0; i < count; ++i) {
        if (at + 2 > index.size()) {
            fail(error, path.string() + ": the index ends inside an entry");
            return nullptr;
        }
        const size_t length = static_cast<size_t>(getN(index.data() + at, 2));
        at += 2;
        if (at + length + 24 > index.size()) {
            fail(error, path.string() + ": the index ends inside an entry");
            return nullptr;
        }
        std::string key(reinterpret_cast<const char *>(index.data() + at), length);
        at += length;
        PakEntry entry{getN(index.data() + at, 8), getN(index.data() + at + 8, 8), getN(index.data() + at + 16, 8)};
        at += 24;
        const size_t slash = key.find('/');
        std::string parseError;
        if (slash == std::string::npos || !parseVfsPath(key.substr(0, slash) + "://" + key.substr(slash + 1), &parseError)) {
            fail(error, path.string() + ": bad entry path '" + key + "'");
            return nullptr;
        }
        if (entry.offset < HEADER_SIZE || entry.offset > indexOffset || entry.size > indexOffset - entry.offset) {
            fail(error, path.string() + ": entry '" + key + "' lies outside the data area");
            return nullptr;
        }
        pak->schemes_.insert(key.substr(0, slash));
        pak->entries_.emplace(std::move(key), entry);
    }
    if (at != index.size() || pak->entries_.size() != count) {
        fail(error, path.string() + ": the index has duplicate entries or trailing bytes");
        return nullptr;
    }
    return pak;
}

std::optional<PakEntry> PakReader::find(std::string_view scheme, std::string_view relative) const {
    const auto it = entries_.find(keyOf(scheme, relative));
    if (it == entries_.end()) {
        return std::nullopt;
    }
    return it->second;
}

bool PakReader::isDirectory(std::string_view scheme, std::string_view relative) const {
    if (relative.empty()) {
        return schemes_.count(std::string(scheme)) > 0;
    }
    const std::string prefix = keyOf(scheme, relative) + "/";
    const auto it = entries_.lower_bound(prefix);
    return it != entries_.end() && it->first.compare(0, prefix.size(), prefix) == 0;
}

std::vector<VfsEntry> PakReader::list(std::string_view scheme, std::string_view relative) const {
    const std::string prefix = keyOf(scheme, relative) + "/";
    std::vector<VfsEntry> result;
    for (auto it = entries_.lower_bound(prefix); it != entries_.end() && it->first.compare(0, prefix.size(), prefix) == 0; ++it) {
        const std::string rest = it->first.substr(prefix.size());
        const size_t slash = rest.find('/');
        VfsEntry entry{rest.substr(0, slash), slash != std::string::npos};
        if (result.empty() || result.back().name != entry.name) { // sorted keys: the children of one directory are adjacent
            result.push_back(std::move(entry));
        }
    }
    return result;
}

std::optional<std::vector<uint8_t>> PakReader::read(std::string_view scheme, std::string_view relative, bool verify, bool *hashFailed,
                                                    std::string *error) const {
    STOK_PROFILE_ZONE("PakReader::read");
    const auto entry = find(scheme, relative);
    if (!entry) {
        fail(error, "not in the archive: " + keyOf(scheme, relative));
        return std::nullopt;
    }
    std::vector<uint8_t> data(static_cast<size_t>(entry->size));
    {
        std::lock_guard lock(mutex_);
        file_.clear();
        file_.seekg(static_cast<std::streamoff>(entry->offset));
        file_.read(reinterpret_cast<char *>(data.data()), static_cast<std::streamsize>(data.size()));
        if (static_cast<size_t>(file_.gcount()) != data.size()) {
            fail(error, "failed reading " + keyOf(scheme, relative) + " from " + path_.string());
            return std::nullopt;
        }
    }
    if (verify && XXH64(data.data(), data.size(), 0) != entry->hash) {
        if (hashFailed) {
            *hashFailed = true;
        }
        fail(error, "corrupt data in " + path_.string() + ": hash mismatch for " + keyOf(scheme, relative));
        return std::nullopt;
    }
    return data;
}

} // namespace stok
