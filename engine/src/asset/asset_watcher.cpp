#include "stok/asset/asset_watcher.hpp"

#include "asset/asset_log.hpp"
#include "asset/process.hpp"
#include "stok/asset/asset_database.hpp"
#include "stok/asset/asset_manager.hpp"
#include "stok/core/frame_stats.hpp"
#include "stok/core/log.hpp"
#include "stok/core/profile.hpp"
#include "stok/core/vfs.hpp"

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <map>
#include <mutex>
#include <thread>
#include <unordered_map>
#include <vector>

namespace stok {

namespace fs = std::filesystem;

namespace {

struct FileState {
    fs::file_time_type modified;
    uintmax_t size = 0;
    bool operator==(const FileState &) const = default;
};
using Snapshot = std::map<std::string, FileState>;

Snapshot takeSnapshot(const fs::path &folder) {
    Snapshot snapshot;
    std::error_code ec;
    for (fs::recursive_directory_iterator it(folder, fs::directory_options::skip_permission_denied, ec), end; !ec && it != end; it.increment(ec)) {
        std::error_code fileError;
        if (!it->is_regular_file(fileError)) {
            continue;
        }
        FileState state;
        state.modified = it->last_write_time(fileError);
        state.size = it->file_size(fileError);
        if (!fileError) {
            snapshot[it->path().generic_string()] = state;
        }
    }
    return snapshot;
}

// The last few lines of the cooker's output: the reason a cook failed.
std::string tail(const std::string &text, size_t maxChars = 600) {
    std::string trimmed = text;
    while (!trimmed.empty() && (trimmed.back() == '\n' || trimmed.back() == '\r' || trimmed.back() == ' ')) {
        trimmed.pop_back();
    }
    return trimmed.size() > maxChars ? "..." + trimmed.substr(trimmed.size() - maxChars) : trimmed;
}

} // namespace

struct AssetWatcher::Impl {
    Vfs &vfs;
    AssetWatcherConfig config;
    fs::path folder; // the real folder of config.assetsRoot

    std::mutex mutex;                // guards `cooked`, `stats` and the wait
    std::condition_variable wake;
    bool stop = false;
    std::vector<Guid> cooked;        // cooked since the last poll()
    AssetWatcherStats stats;

    AssetDatabase database;          // the thread's own
    Snapshot snapshot;
    std::unordered_map<Guid, uint64_t> lastHash; // the source hash each asset had at the previous scan
    std::thread thread;

    Impl(Vfs &vfsRef, const AssetWatcherConfig &cfg) : vfs(vfsRef), config(cfg) {}

    void run();
    void scanAndCook();
};

void AssetWatcher::Impl::scanAndCook() {
    STOK_PROFILE_ZONE("asset watcher scan");
    database.scan(vfs, config.assetsRoot, false);
    for (const AssetRecord &record : database.report().assets) {
        const auto known = lastHash.find(record.guid);
        const bool changed = known == lastHash.end() || known->second != record.hash;
        lastHash[record.guid] = record.hash; // a failed cook is not retried until the content changes again
        if (!changed || !database.needsCook(vfs, record.guid)) {
            continue;
        }
        {
            std::lock_guard lock(mutex);
            ++stats.cooks;
        }
        STOK_LOG_INFO(Asset, "hot reload: {} changed, cooking", record.path);
        const ProcessResult cook = runProcess(config.cookerExe, {"cook", "--project", config.projectFolder.string(), "--only", record.guid.toString()});
        std::lock_guard lock(mutex);
        if (cook.started && cook.exitCode == 0) {
            cooked.push_back(record.guid);
        } else {
            ++stats.cookFailures;
            STOK_LOG_ERROR(Asset, "hot reload: cooking {} failed ({}), the old version stays: {}", record.path,
                           cook.started ? "exit code " + std::to_string(cook.exitCode) : "not started", tail(cook.output));
        }
    }
}

void AssetWatcher::Impl::run() {
    std::unique_lock lock(mutex);
    while (!stop) {
        wake.wait_for(lock, std::chrono::milliseconds(config.intervalMs), [this] { return stop; });
        if (stop) {
            break;
        }
        lock.unlock();
        Snapshot now = takeSnapshot(folder);
        lock.lock();
        ++stats.polls;
        if (now == snapshot) {
            continue;
        }
        snapshot = std::move(now);
        ++stats.changesSeen;
        lock.unlock();
        scanAndCook();
        lock.lock();
    }
}

AssetWatcher::AssetWatcher(Vfs &vfs, const AssetWatcherConfig &config) : impl_(std::make_unique<Impl>(vfs, config)) {
    std::string error;
    const std::optional<fs::path> folder = vfs.resolveToDisk(config.assetsRoot, false, &error);
    if (!folder) {
        STOK_LOG_ERROR(Asset, "hot reload cannot watch {}: {}", config.assetsRoot, error);
        return;
    }
    impl_->folder = *folder;
    impl_->snapshot = takeSnapshot(impl_->folder);
    impl_->database.scan(vfs, config.assetsRoot, false);
    for (const AssetRecord &record : impl_->database.report().assets) {
        impl_->lastHash[record.guid] = record.hash;
    }
    STOK_LOG_INFO(Asset, "hot reload watching {} ({} files, {} assets) every {} ms", impl_->folder.string(), impl_->snapshot.size(),
                  impl_->database.size(), config.intervalMs);
    impl_->thread = std::thread([impl = impl_.get()] { impl->run(); });
}

AssetWatcher::~AssetWatcher() {
    {
        std::lock_guard lock(impl_->mutex);
        impl_->stop = true;
    }
    impl_->wake.notify_all();
    if (impl_->thread.joinable()) {
        impl_->thread.join();
    }
}

void AssetWatcher::poll(AssetManager &assets) {
    std::vector<Guid> cooked;
    {
        std::lock_guard lock(impl_->mutex);
        cooked.swap(impl_->cooked);
        impl_->stats.reloadsRequested += static_cast<int64_t>(cooked.size());
    }
    for (const Guid &guid : cooked) {
        assets.reload(guid);
    }
}

AssetWatcherStats AssetWatcher::stats() const {
    std::lock_guard lock(impl_->mutex);
    return impl_->stats;
}

void AssetWatcher::publishStats(FrameStats &out) const {
    const AssetWatcherStats s = stats();
    out.setCounter("asset.watcher.polls", s.polls);
    out.setCounter("asset.watcher.changes", s.changesSeen);
    out.setCounter("asset.watcher.cooks", s.cooks);
    out.setCounter("asset.watcher.cook_failures", s.cookFailures);
    out.setCounter("asset.watcher.reloads_requested", s.reloadsRequested);
}

} // namespace stok
