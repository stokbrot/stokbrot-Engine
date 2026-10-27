#include "stok/core/vfs.hpp"

#include "stok/core/log.hpp"
#include "stok/core/pak.hpp"
#include "stok/core/profile.hpp"

#include <algorithm>
#include <array>
#include <cctype>
#include <fstream>
#include <map>

STOK_DEFINE_LOG_CATEGORY(Vfs, "vfs")

namespace stok {

namespace fs = std::filesystem;

namespace {

constexpr std::array<std::string_view, 4> SCHEMES = {"engine", "project", "user", "cache"};

bool isKnownScheme(std::string_view scheme) {
    return std::find(SCHEMES.begin(), SCHEMES.end(), scheme) != SCHEMES.end();
}

std::string knownSchemes() {
    std::string text;
    for (const auto scheme : SCHEMES) {
        text += (text.empty() ? "" : ", ") + std::string(scheme);
    }
    return text;
}

// Virtual paths are UTF-8; std::filesystem would read a plain std::string in the ANSI code page.
fs::path toPath(const std::string &utf8) {
    return fs::path(std::u8string(reinterpret_cast<const char8_t *>(utf8.data()), utf8.size()));
}

std::string toUtf8(const fs::path &path) {
    const std::u8string text = path.u8string();
    return std::string(reinterpret_cast<const char *>(text.data()), text.size());
}

// Names Windows treats as devices, with or without an extension ("nul", "NUL.txt", "com1").
bool isReservedDeviceName(std::string_view segment) {
    std::string stem(segment.substr(0, segment.find('.')));
    std::transform(stem.begin(), stem.end(), stem.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    if (stem == "con" || stem == "prn" || stem == "aux" || stem == "nul") {
        return true;
    }
    return stem.size() == 4 && (stem.rfind("com", 0) == 0 || stem.rfind("lpt", 0) == 0) &&
           stem[3] >= '0' && stem[3] <= '9';
}

// "" if the segment is fine, otherwise why not
std::string segmentProblem(std::string_view segment) {
    if (segment.empty()) {
        return "empty path segment (\"//\" or a leading slash)";
    }
    if (segment == ".") {
        return "'.' is not allowed in a path";
    }
    if (segment == "..") {
        return "'..' is not allowed in a path";
    }
    for (const char c : segment) {
        if (c == '\\') {
            return "backslash is not allowed, use '/'";
        }
        if (c == ':') {
            return "':' is not allowed in a path";
        }
        if (static_cast<unsigned char>(c) < 0x20) {
            return "control characters are not allowed in a path";
        }
        if (c == '<' || c == '>' || c == '"' || c == '|' || c == '?' || c == '*') {
            return std::string("'") + c + "' is not allowed in a path";
        }
    }
    if (segment.back() == '.' || segment.back() == ' ') {
        return "a name must not end with '.' or ' ' (Windows ignores them)";
    }
    if (isReservedDeviceName(segment)) {
        return "'" + std::string(segment) + "' is a reserved Windows device name";
    }
    return {};
}

// Is `candidate` (which may not exist yet) inside `root` once links are resolved?
bool isInside(const fs::path &root, const fs::path &candidate) {
    std::error_code ec;
    const fs::path resolved = fs::weakly_canonical(candidate, ec);
    if (ec) {
        return false;
    }
    const fs::path relative = resolved.lexically_relative(root);
    return !relative.empty() && *relative.begin() != "..";
}

} // namespace

std::optional<VfsPath> parseVfsPath(std::string_view text, std::string *error) {
    auto fail = [&](const std::string &message) -> std::optional<VfsPath> {
        if (error) {
            *error = "invalid virtual path '" + std::string(text) + "': " + message;
        }
        return std::nullopt;
    };

    const size_t separator = text.find("://");
    if (separator == std::string_view::npos) {
        return fail("expected scheme://path, for example engine://config/engine.cfg");
    }
    const std::string_view scheme = text.substr(0, separator);
    if (!isKnownScheme(scheme)) {
        return fail("unknown scheme '" + std::string(scheme) + "' (known: " + knownSchemes() + ")");
    }

    std::string_view rest = text.substr(separator + 3);
    if (!rest.empty() && rest.front() == '/') {
        return fail("a leading slash is not allowed: paths are relative to the mount (use " +
                    std::string(scheme) + "://name)");
    }
    if (!rest.empty() && rest.back() == '/') {
        rest.remove_suffix(1); // one trailing slash marks a directory: engine://config/
    }

    VfsPath result;
    result.scheme = std::string(scheme);
    while (!rest.empty()) {
        const size_t slash = rest.find('/');
        const std::string_view segment = rest.substr(0, slash);
        if (const std::string problem = segmentProblem(segment); !problem.empty()) {
            return fail(problem);
        }
        result.relative += (result.relative.empty() ? "" : "/") + std::string(segment);
        if (slash == std::string_view::npos) {
            break;
        }
        rest = rest.substr(slash + 1);
        if (rest.empty()) { // "a//": a second trailing slash leaves an empty segment
            return fail(segmentProblem(""));
        }
    }
    return result;
}

Vfs::Vfs() = default;
Vfs::~Vfs() = default;

bool Vfs::fail(std::string *error, const std::string &message) const {
    ++failures_;
    if (error) {
        *error = message;
    }
    return false;
}

bool Vfs::mountFolder(std::string_view scheme, const fs::path &folder, int priority, bool writable,
                      std::string *error) {
    if (!isKnownScheme(scheme)) {
        return fail(error, "cannot mount: unknown scheme '" + std::string(scheme) + "' (known: " + knownSchemes() + ")");
    }
    std::error_code ec;
    if (writable) {
        fs::create_directories(folder, ec);
        if (ec) {
            return fail(error, "cannot create folder " + folder.string() + ": " + ec.message());
        }
    }
    if (!fs::is_directory(folder, ec)) {
        return fail(error, "cannot mount " + folder.string() + ": not a folder");
    }
    const fs::path root = fs::canonical(folder, ec);
    if (ec) {
        return fail(error, "cannot mount " + folder.string() + ": " + ec.message());
    }

    std::lock_guard lock(mutex_);
    for (const Mount &mount : mounts_) {
        if (mount.scheme == scheme && mount.root == root) {
            return fail(error, "cannot mount " + root.string() + ": already mounted as " + std::string(scheme) + "://");
        }
    }
    mounts_.push_back({std::string(scheme), root, priority, writable, nextOrder_++});
    STOK_LOG_DEBUG(Vfs, "mounted {}:// -> {} (priority {}, {})", scheme, root.string(), priority,
                   writable ? "writable" : "read-only");
    return true;
}

bool Vfs::mountArchive(const fs::path &pakFile, int priority, std::string *error) {
    STOK_PROFILE_ZONE("Vfs::mountArchive");
    std::shared_ptr<PakReader> pak = PakReader::open(pakFile, error);
    if (!pak) {
        ++failures_;
        return false;
    }
    std::error_code ec;
    const fs::path root = fs::canonical(pakFile, ec);
    for (const std::string &scheme : pak->schemes()) {
        if (!isKnownScheme(scheme)) {
            return fail(error, "cannot mount " + root.string() + ": it holds files for the unknown scheme '" + scheme + "'");
        }
    }
    std::lock_guard lock(mutex_);
    for (const Mount &mount : mounts_) {
        if (mount.pak && mount.root == root) {
            return fail(error, "cannot mount " + root.string() + ": already mounted");
        }
    }
    for (const std::string &scheme : pak->schemes()) {
        mounts_.push_back({scheme, root, priority, false, nextOrder_++, pak});
    }
    ++archiveMounts_;
    STOK_LOG_INFO(Vfs, "mounted archive {} ({} files, {} bytes, priority {})", root.string(), pak->entryCount(), pak->totalBytes(), priority);
    return true;
}

bool Vfs::unmountFolder(std::string_view scheme, const fs::path &folder) {
    std::error_code ec;
    fs::path root = fs::canonical(folder, ec);
    if (ec) {
        root = folder.lexically_normal(); // folder is gone: compare as given
    }
    std::lock_guard lock(mutex_);
    const auto it = std::find_if(mounts_.begin(), mounts_.end(),
                                 [&](const Mount &m) { return m.scheme == scheme && m.root == root; });
    if (it == mounts_.end()) {
        return false;
    }
    STOK_LOG_DEBUG(Vfs, "unmounted {}:// -> {}", scheme, root.string());
    mounts_.erase(it);
    return true;
}

bool Vfs::isMounted(std::string_view scheme) const {
    std::lock_guard lock(mutex_);
    return std::any_of(mounts_.begin(), mounts_.end(), [&](const Mount &m) { return m.scheme == scheme; });
}

std::vector<Vfs::Mount> Vfs::mountsFor(const std::string &scheme) const {
    std::vector<Mount> result;
    {
        std::lock_guard lock(mutex_);
        for (const Mount &mount : mounts_) {
            if (mount.scheme == scheme) {
                result.push_back(mount);
            }
        }
    }
    std::sort(result.begin(), result.end(), [](const Mount &a, const Mount &b) {
        if (a.priority != b.priority) {
            return a.priority > b.priority;
        }
        if (static_cast<bool>(a.pak) != static_cast<bool>(b.pak)) {
            return !a.pak; // a loose folder wins over an archive
        }
        return a.order > b.order;
    });
    return result;
}

std::optional<Vfs::Located> Vfs::locate(const VfsPath &path, std::string *error) const {
    const std::vector<Mount> mounts = mountsFor(path.scheme);
    if (mounts.empty()) {
        fail(error, "nothing is mounted for " + path.scheme + "://");
        return std::nullopt;
    }
    const fs::path relative = toPath(path.relative);
    for (const Mount &mount : mounts) {
        if (mount.pak) {
            if (mount.pak->find(path.scheme, path.relative) || mount.pak->isDirectory(path.scheme, path.relative)) {
                return Located{{}, mount.pak};
            }
            continue;
        }
        const fs::path candidate = path.relative.empty() ? mount.root : mount.root / relative;
        std::error_code ec;
        if (!fs::exists(candidate, ec)) {
            continue;
        }
        if (!isInside(mount.root, candidate) && candidate != mount.root) {
            STOK_LOG_WARN(Vfs, "refusing {}://{}: a link inside the mount leads outside {}", path.scheme,
                          path.relative, mount.root.string());
            continue;
        }
        return Located{candidate, nullptr};
    }
    ++misses_; // not an error by itself: callers probe for optional files
    if (error) {
        *error = "not found: " + path.scheme + "://" + path.relative;
    }
    return std::nullopt;
}

bool Vfs::exists(std::string_view text) const {
    const auto path = parseVfsPath(text, nullptr);
    if (!path) {
        ++failures_;
        return false;
    }
    return locate(*path, nullptr).has_value();
}

std::optional<std::vector<uint8_t>> Vfs::readFile(std::string_view text, std::string *error) const {
    STOK_PROFILE_ZONE("Vfs::readFile");
    std::string parseError;
    const auto path = parseVfsPath(text, &parseError);
    if (!path) {
        fail(error, parseError);
        return std::nullopt;
    }
    const auto found = locate(*path, error);
    if (!found) {
        return std::nullopt;
    }
    if (found->pak) {
        bool hashFailed = false;
        if (!found->pak->find(path->scheme, path->relative)) {
            fail(error, std::string(text) + " is a directory, not a file");
            return std::nullopt;
        }
        auto data = found->pak->read(path->scheme, path->relative, true, &hashFailed, error);
        if (!data) {
            ++failures_;
            if (hashFailed) {
                ++archiveHashFailures_;
                STOK_LOG_ERROR(Vfs, "{}", error ? *error : std::string("archive hash mismatch"));
            }
            return std::nullopt;
        }
        ++reads_;
        ++archiveReads_;
        bytesRead_ += static_cast<int64_t>(data->size());
        archiveBytesRead_ += static_cast<int64_t>(data->size());
        STOK_LOG_TRACE(Vfs, "read {} from an archive ({} bytes)", text, data->size());
        return data;
    }
    const fs::path *real = &found->disk;
    std::error_code ec;
    if (fs::is_directory(*real, ec)) {
        fail(error, std::string(text) + " is a directory, not a file");
        return std::nullopt;
    }
    std::ifstream file(*real, std::ios::binary);
    if (!file) {
        fail(error, "cannot open " + std::string(text));
        return std::nullopt;
    }
    std::vector<uint8_t> data(static_cast<size_t>(fs::file_size(*real, ec)));
    if (ec) {
        fail(error, "cannot get the size of " + std::string(text) + ": " + ec.message());
        return std::nullopt;
    }
    file.read(reinterpret_cast<char *>(data.data()), static_cast<std::streamsize>(data.size()));
    if (static_cast<size_t>(file.gcount()) != data.size()) {
        fail(error, "failed while reading " + std::string(text));
        return std::nullopt;
    }
    ++reads_;
    bytesRead_ += static_cast<int64_t>(data.size());
    STOK_LOG_TRACE(Vfs, "read {} ({} bytes)", text, data.size());
    return data;
}

std::optional<std::string> Vfs::readText(std::string_view path, std::string *error) const {
    const auto data = readFile(path, error);
    if (!data) {
        return std::nullopt;
    }
    return std::string(reinterpret_cast<const char *>(data->data()), data->size());
}

bool Vfs::writeFile(std::string_view text, std::string_view data, std::string *error) {
    STOK_PROFILE_ZONE("Vfs::writeFile");
    std::string parseError;
    const auto path = parseVfsPath(text, &parseError);
    if (!path) {
        return fail(error, parseError);
    }
    if (path->relative.empty()) {
        return fail(error, "cannot write to " + std::string(text) + ": that is a mount root, not a file");
    }
    const std::vector<Mount> mounts = mountsFor(path->scheme);
    const auto writable = std::find_if(mounts.begin(), mounts.end(), [](const Mount &m) { return m.writable; });
    if (writable == mounts.end()) {
        return fail(error, mounts.empty() ? "nothing is mounted for " + path->scheme + "://"
                                          : path->scheme + ":// has no writable mount (cannot write " + std::string(text) + ")");
    }

    const fs::path target = writable->root / toPath(path->relative);
    if (!isInside(writable->root, target)) {
        return fail(error, "refusing to write " + std::string(text) + ": a link inside the mount leads outside it");
    }
    std::error_code ec;
    if (fs::is_directory(target, ec)) {
        return fail(error, std::string(text) + " is a directory, not a file");
    }
    fs::create_directories(target.parent_path(), ec);
    if (ec) {
        return fail(error, "cannot create folder for " + std::string(text) + ": " + ec.message());
    }

    // temp file + rename: a crash never leaves a half-written file under the real name
    fs::path temporary = target;
    temporary += ".tmp";
    {
        std::ofstream file(temporary, std::ios::binary | std::ios::trunc);
        if (!file) {
            return fail(error, "cannot open " + toUtf8(temporary) + " for writing");
        }
        file.write(data.data(), static_cast<std::streamsize>(data.size()));
        file.flush();
        if (!file) {
            fs::remove(temporary, ec);
            return fail(error, "failed while writing " + std::string(text));
        }
    }
    fs::rename(temporary, target, ec);
    if (ec) {
        fs::remove(temporary, ec);
        return fail(error, "cannot replace " + std::string(text) + ": " + ec.message());
    }
    ++writes_;
    bytesWritten_ += static_cast<int64_t>(data.size());
    STOK_LOG_TRACE(Vfs, "wrote {} ({} bytes)", text, data.size());
    return true;
}

std::optional<std::vector<VfsEntry>> Vfs::listDirectory(std::string_view text, std::string *error) const {
    STOK_PROFILE_ZONE("Vfs::listDirectory");
    std::string parseError;
    const auto path = parseVfsPath(text, &parseError);
    if (!path) {
        fail(error, parseError);
        return std::nullopt;
    }
    const std::vector<Mount> mounts = mountsFor(path->scheme);
    if (mounts.empty()) {
        fail(error, "nothing is mounted for " + path->scheme + "://");
        return std::nullopt;
    }

    std::map<std::string, VfsEntry> merged; // by name, so the result is sorted and unique
    bool found = false;
    for (const Mount &mount : mounts) {
        if (mount.pak) {
            if (mount.pak->isDirectory(path->scheme, path->relative)) {
                found = true;
                for (VfsEntry &entry : mount.pak->list(path->scheme, path->relative)) {
                    merged.emplace(entry.name, entry);
                }
            }
            continue;
        }
        const fs::path directory = path->relative.empty() ? mount.root : mount.root / toPath(path->relative);
        std::error_code ec;
        if (!fs::is_directory(directory, ec) || (directory != mount.root && !isInside(mount.root, directory))) {
            continue;
        }
        found = true;
        for (fs::directory_iterator it(directory, ec), end; !ec && it != end; it.increment(ec)) {
            std::error_code entryEc;
            VfsEntry entry{toUtf8(it->path().filename()), it->is_directory(entryEc)};
            merged.emplace(entry.name, entry); // the higher-priority mount keeps its entry
        }
    }
    if (!found) {
        fail(error, "not a directory: " + std::string(text));
        return std::nullopt;
    }
    std::vector<VfsEntry> result;
    result.reserve(merged.size());
    for (auto &[name, entry] : merged) {
        result.push_back(std::move(entry));
    }
    return result;
}

std::optional<fs::path> Vfs::resolveToDisk(std::string_view text, bool forWrite, std::string *error) const {
    std::string parseError;
    const auto path = parseVfsPath(text, &parseError);
    if (!path) {
        fail(error, parseError);
        return std::nullopt;
    }
    if (!forWrite) {
        const auto found = locate(*path, error);
        if (!found) {
            return std::nullopt;
        }
        if (found->pak) {
            fail(error, std::string(text) + " is inside the archive " + found->pak->path().string() + " and has no disk path");
            return std::nullopt;
        }
        return found->disk;
    }
    const std::vector<Mount> mounts = mountsFor(path->scheme);
    const auto writable = std::find_if(mounts.begin(), mounts.end(), [](const Mount &m) { return m.writable; });
    if (writable == mounts.end()) {
        fail(error, path->scheme + ":// has no writable mount");
        return std::nullopt;
    }
    const fs::path target = path->relative.empty() ? writable->root : writable->root / toPath(path->relative);
    if (target != writable->root && !isInside(writable->root, target)) {
        fail(error, "a link inside the mount leads outside it: " + std::string(text));
        return std::nullopt;
    }
    return target;
}

VfsStats Vfs::stats() const {
    return {reads_.load(),    writes_.load(),         bytesRead_.load(),    bytesWritten_.load(),       misses_.load(),
            failures_.load(), archiveMounts_.load(), archiveReads_.load(), archiveBytesRead_.load(), archiveHashFailures_.load()};
}

} // namespace stok
