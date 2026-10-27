#include "stok/game/data_store.hpp"

#include "stok/core/frame_stats.hpp"
#include "stok/core/log.hpp"
#include "stok/core/profile.hpp"

#include <nlohmann/json.hpp>

#include <chrono>
#include <filesystem>
#include <system_error>

namespace stok {

namespace {

STOK_DEFINE_LOG_CATEGORY(DataLog, "data")

namespace fs = std::filesystem;

int64_t nowNanoseconds() {
    return std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
}

} // namespace

DataStore::DataStore(const TypeRegistry &types, Vfs &vfs, std::string directory) : types_(types), vfs_(vfs), directory_(std::move(directory)) {
    while (directory_.size() > 1 && directory_.back() == '/') {
        directory_.pop_back();
    }
}

DataStore::~DataStore() {
    for (auto &[name, entry] : entries_) {
        destroyObject(entry);
    }
}

void DataStore::destroyObject(Entry &entry) {
    if (!entry.object) {
        return;
    }
    const DataTypeInfo *info = types_.findStruct(entry.typeName);
    if (info && info->typeHash == entry.typeHash && info->destroy) {
        info->destroy(entry.object);
    } else {
        // the struct is gone (its module was unloaded without suspend()): the destructor is not reachable any more
        STOK_LOG_ERROR(DataLog, "{}: the data object of '{}' could not be destroyed, its struct is not registered any more (leaked)", entry.path,
                       entry.typeName);
    }
    entry.object = nullptr;
}

bool DataStore::load(const std::string &name, Entry &entry) {
    STOK_PROFILE_ZONE("DataStore::load");
    const bool hadData = entry.object != nullptr;
    // a message from here is logged here; one from dataFromJson was logged there
    auto fail = [&](std::string message, bool logged) {
        ++failures_;
        entry.error = std::move(message);
        if (!logged) {
            STOK_LOG_WARN(DataLog, "data file refused: {}{}", entry.error, hadData ? " (the last good data keeps running)" : "");
        } else if (hadData) {
            STOK_LOG_WARN(DataLog, "{}: the last good data keeps running", entry.path);
        }
        return false;
    };

    std::string error;
    const std::optional<std::string> text = vfs_.readText(entry.path, &error);
    if (!text) {
        return fail(error, false);
    }
    std::string typeName;
    try {
        const nlohmann::json json = nlohmann::json::parse(*text);
        if (!json.is_object()) {
            return fail(entry.path + ": expects an object", false);
        }
        const auto it = json.find("$type");
        if (it == json.end() || !it->is_string()) {
            return fail(entry.path + ": $type: expects the name of a registered data struct", false);
        }
        typeName = it->get<std::string>();
    } catch (const nlohmann::json::exception &e) {
        return fail(entry.path + ": " + e.what(), false);
    }
    const DataTypeInfo *info = types_.findStruct(typeName);
    if (!info || !info->create || !info->destroy || !info->assign) {
        return fail(entry.path + ": $type: '" + typeName + "' is not a registered data struct (is the game module loaded?)", false);
    }
    void *fresh = info->create();
    if (!dataFromJson(types_, typeName, *text, entry.path, fresh, &error)) {
        info->destroy(fresh);
        return fail(error, true);
    }
    if (entry.object && entry.typeHash == info->typeHash && entry.typeName == typeName) {
        info->assign(entry.object, fresh); // the address of the running data stays the same
        info->destroy(fresh);
    } else {
        destroyObject(entry);
        entry.object = fresh;
        entry.typeName = typeName;
        entry.typeHash = info->typeHash;
    }
    entry.error.clear();
    if (hadData) {
        ++reloads_;
        STOK_LOG_INFO(DataLog, "data file '{}' reloaded ({})", name, entry.path);
    } else {
        STOK_LOG_INFO(DataLog, "data file '{}' loaded: {} ({})", name, typeName, entry.path);
    }
    return true;
}

size_t DataStore::scan() {
    STOK_PROFILE_ZONE("DataStore::scan");
    if (const auto listing = vfs_.listDirectory(directory_, nullptr)) { // no data folder is normal
        for (const VfsEntry &file : *listing) {
            const fs::path name(file.name);
            if (!file.isDirectory && name.extension() == ".json") {
                entries_[name.stem().string()].path = directory_ + "/" + file.name;
            }
        }
    }
    size_t changed = 0;
    for (auto &[name, entry] : entries_) {
        std::string error;
        const std::optional<fs::path> disk = vfs_.resolveToDisk(entry.path, false, &error);
        std::error_code ec;
        const uint64_t size = disk ? static_cast<uint64_t>(fs::file_size(*disk, ec)) : 0;
        const int64_t time = disk && !ec ? static_cast<int64_t>(fs::last_write_time(*disk, ec).time_since_epoch().count()) : 0;
        if (!disk && !entry.seen && vfs_.exists(entry.path)) { // Task 12.1b: inside a .stokpak, no disk file to watch: loaded once
            entry.seen = true;
            if (load(name, entry)) {
                ++changed;
            }
            continue;
        }
        if (!disk || ec) {
            continue; // deleted (or inside an archive and already loaded): the data keeps running
        }
        if (entry.seen && entry.size == size && entry.time == time) {
            continue;
        }
        entry.seen = true;
        entry.size = size;
        entry.time = time;
        if (load(name, entry)) {
            ++changed;
        }
    }
    return changed;
}

size_t DataStore::poll() {
    const int64_t now = nowNanoseconds();
    if (now < nextPollNanoseconds_) {
        return 0;
    }
    nextPollNanoseconds_ = now + pollMilliseconds_ * 1000000;
    return scan();
}

const void *DataStore::find(std::string_view name, size_t typeHash) const {
    const auto it = entries_.find(std::string(name));
    if (it == entries_.end() || !it->second.object || it->second.typeHash != typeHash) {
        return nullptr;
    }
    return it->second.object;
}

std::vector<std::pair<std::string, std::string>> DataStore::errors() const {
    std::vector<std::pair<std::string, std::string>> list;
    for (const auto &[name, entry] : entries_) {
        if (!entry.error.empty()) {
            list.emplace_back(name, entry.error);
        }
    }
    return list;
}

void DataStore::suspend() {
    for (auto &[name, entry] : entries_) {
        destroyObject(entry);
        entry.seen = false;
    }
}

void DataStore::resume() {
    for (auto &[name, entry] : entries_) {
        entry.seen = false;
        entry.error.clear();
    }
    scan();
}

std::vector<std::string> DataStore::names() const {
    std::vector<std::string> out;
    for (const auto &[name, entry] : entries_) {
        if (entry.object) {
            out.push_back(name);
        }
    }
    return out;
}

size_t DataStore::loadedCount() const {
    size_t count = 0;
    for (const auto &[name, entry] : entries_) {
        count += entry.object ? 1 : 0;
    }
    return count;
}

void DataStore::publishStats(FrameStats &out) const {
    out.setCounter("data.files", static_cast<int64_t>(entries_.size()));
    out.setCounter("data.loaded", static_cast<int64_t>(loadedCount()));
    out.setCounter("data.reloads", reloads_);
    out.setCounter("data.reload_failures", failures_);
    out.setCounter("data.errors", static_cast<int64_t>(errors().size()));
}

void attachDataStore(World &world, DataStore *store) {
    auto &ctx = world.registry().ctx();
    if (DataStore **slot = ctx.find<DataStore *>()) {
        *slot = store;
    } else {
        ctx.emplace<DataStore *>(store);
    }
}

DataStore *dataStore(World &world) {
    DataStore **slot = world.registry().ctx().find<DataStore *>();
    return slot ? *slot : nullptr;
}

void registerDataCVars(CVarRegistry &registry) {
    if (registry.exists("data.hot_reload")) {
        return;
    }
    registry.add<bool>("data.hot_reload", true, "Watch the data files in project://data and reload a changed one while the program runs (Task 8.5; read when the program starts)");
    registry.add<int64_t>("data.poll_ms", 250, "How often the data files are looked at, in milliseconds", CVAR_NONE, [](const CVarValue &value) -> std::string {
        const int64_t ms = std::get<int64_t>(value);
        return ms >= 0 && ms <= 60000 ? std::string() : "must be between 0 and 60000";
    });
    registry.add<int64_t>("data.exit_after_reloads", 0, "Test aid: the player exits once this many data file reloads happened, successful or not; 0 = never",
                          CVAR_NONE, [](const CVarValue &value) -> std::string {
                              return std::get<int64_t>(value) >= 0 ? std::string() : "must not be negative";
                          });
}

} // namespace stok
