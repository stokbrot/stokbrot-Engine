#include "stok/asset/asset_database.hpp"

#include "asset/asset_log.hpp"
#include "stok/asset/cooked_asset.hpp"
#include "stok/core/profile.hpp"
#include "stok/core/vfs.hpp"

#include <nlohmann/json.hpp>
#include <xxhash.h>

#include <algorithm>
#include <cctype>
#include <chrono>
#include <set>

STOK_DEFINE_LOG_CATEGORY(Asset, "asset")

namespace stok {

namespace {

using Json = nlohmann::json;

constexpr std::string_view META_SUFFIX = ".meta";

std::string lowerExtension(std::string_view path) {
    const size_t slash = path.find_last_of('/');
    const size_t dot = path.find_last_of('.');
    if (dot == std::string_view::npos || (slash != std::string_view::npos && dot < slash)) {
        return {};
    }
    std::string extension(path.substr(dot));
    std::transform(extension.begin(), extension.end(), extension.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return extension;
}

bool endsWith(std::string_view text, std::string_view suffix) {
    return text.size() >= suffix.size() && text.substr(text.size() - suffix.size()) == suffix;
}

struct ParsedMeta {
    Guid guid;
    std::string importer;
    std::string settings;
};

std::optional<ParsedMeta> parseMeta(const std::string &text, std::string *error) {
    const Json json = Json::parse(text, nullptr, false);
    if (json.is_discarded() || !json.is_object()) {
        *error = "not a JSON object";
        return std::nullopt;
    }
    const auto version = json.find("metaVersion");
    if (version == json.end() || !version->is_number_integer()) {
        *error = "missing integer \"metaVersion\"";
        return std::nullopt;
    }
    if (version->get<int64_t>() != META_VERSION) {
        *error = std::format("unsupported metaVersion {} (this engine reads {})", version->get<int64_t>(), META_VERSION);
        return std::nullopt;
    }
    ParsedMeta meta;
    const auto guid = json.find("guid");
    const auto parsed = (guid != json.end() && guid->is_string()) ? Guid::parse(guid->get<std::string>()) : std::nullopt;
    if (!parsed) {
        *error = "\"guid\" must be 32 hex digits and not all zero";
        return std::nullopt;
    }
    meta.guid = *parsed;
    const auto importer = json.find("importer");
    if (importer == json.end() || !importer->is_string() || importer->get<std::string>().empty()) {
        *error = "missing \"importer\" string";
        return std::nullopt;
    }
    meta.importer = importer->get<std::string>();
    const auto settings = json.find("settings");
    if (settings == json.end() || !settings->is_object()) {
        *error = "missing \"settings\" object";
        return std::nullopt;
    }
    meta.settings = settings->dump(); // compact, keys sorted: the same settings always give the same text
    return meta;
}

std::string newMetaText(const ParsedMeta &meta) {
    Json json;
    json["metaVersion"] = META_VERSION;
    json["guid"] = meta.guid.toString();
    json["importer"] = meta.importer;
    json["settings"] = Json::object();
    return json.dump(2) + "\n";
}

uint64_t hashAsset(const std::vector<uint8_t> &source, const std::string &settings) {
    XXH3_state_t *state = XXH3_createState();
    XXH3_64bits_reset(state);
    const uint64_t sourceSize = source.size(); // length first, so source and settings cannot run into each other
    XXH3_64bits_update(state, &sourceSize, sizeof(sourceSize));
    XXH3_64bits_update(state, source.data(), source.size());
    XXH3_64bits_update(state, settings.data(), settings.size());
    const uint64_t hash = XXH3_64bits_digest(state);
    XXH3_freeState(state);
    return hash;
}

std::string hashText(uint64_t hash) {
    return std::format("{:016x}", hash);
}

class Walker {
  public:
    Walker(Vfs &vfs, bool fix, ScanReport &report) : vfs_(vfs), fix_(fix), report_(report) {}

    void walk(const std::string &directory) {
        std::string error;
        const auto entries = vfs_.listDirectory(directory, &error);
        if (!entries) {
            report_.ioErrors.push_back({directory, error});
            return;
        }
        std::set<std::string, std::less<>> files;
        for (const VfsEntry &entry : *entries) {
            if (!entry.isDirectory) {
                files.insert(entry.name);
            }
        }
        for (const VfsEntry &entry : *entries) {
            const std::string path = directory + "/" + entry.name;
            if (entry.isDirectory) {
                walk(path);
            } else if (endsWith(entry.name, META_SUFFIX)) {
                ++report_.metaFiles;
                const std::string sourceName = entry.name.substr(0, entry.name.size() - META_SUFFIX.size());
                if (!files.contains(sourceName)) {
                    report_.orphanMetas.push_back(path);
                    STOK_LOG_WARN(Asset, "orphan meta (source file is gone): {}", path);
                }
            } else if (const auto type = assetTypeFromPath(entry.name)) {
                ++report_.sourceFiles;
                source(path, *type, files.contains(entry.name + std::string(META_SUFFIX)));
            }
        }
    }

    std::vector<AssetRecord> takeRecords() { return std::move(records_); }

  private:
    void source(const std::string &path, AssetType type, bool hasMeta) {
        const std::string metaPath = path + std::string(META_SUFFIX);
        ParsedMeta meta;
        if (hasMeta) {
            std::string error;
            const auto text = vfs_.readText(metaPath, &error);
            if (!text) {
                report_.ioErrors.push_back({metaPath, error});
                return;
            }
            const auto parsed = parseMeta(*text, &error);
            if (!parsed) {
                report_.invalidMetas.push_back({metaPath, error});
                STOK_LOG_ERROR(Asset, "invalid meta {}: {}", metaPath, error);
                return;
            }
            meta = *parsed;
        } else if (!fix_) {
            report_.missingMetas.push_back(path);
            STOK_LOG_WARN(Asset, "no meta for {} (run the cooker scan with --fix)", path);
            return;
        } else {
            meta.guid = Guid::generate();
            meta.importer = assetTypeName(type);
            meta.settings = "{}";
        }

        std::string error;
        const auto bytes = vfs_.readFile(path, &error);
        if (!bytes) {
            report_.ioErrors.push_back({path, error});
            return;
        }
        if (!hasMeta) {
            if (!vfs_.writeFile(metaPath, newMetaText(meta), &error)) {
                report_.ioErrors.push_back({metaPath, error});
                STOK_LOG_ERROR(Asset, "cannot write {}: {}", metaPath, error);
                return;
            }
            report_.createdMetas.push_back(path);
            STOK_LOG_INFO(Asset, "created {} ({})", metaPath, meta.guid.toString());
        }
        report_.bytesHashed += static_cast<int64_t>(bytes->size());
        records_.push_back({meta.guid, path, type, meta.importer, meta.settings, hashAsset(*bytes, meta.settings)});
    }

    Vfs &vfs_;
    bool fix_;
    ScanReport &report_;
    std::vector<AssetRecord> records_;
};

} // namespace

const char *assetTypeName(AssetType type) {
    switch (type) {
    case AssetType::Model: return "model";
    case AssetType::Texture: return "texture";
    case AssetType::Material: return "material";
    }
    return "unknown";
}

std::optional<AssetType> assetTypeFromPath(std::string_view path) {
    const std::string extension = lowerExtension(path);
    if (extension == ".gltf" || extension == ".glb") {
        return AssetType::Model;
    }
    if (extension == ".png" || extension == ".jpg" || extension == ".jpeg" || extension == ".tga" ||
        extension == ".hdr") {
        return AssetType::Texture;
    }
    if (extension == ".mat") {
        return AssetType::Material;
    }
    return std::nullopt;
}

const ScanReport &AssetDatabase::scan(Vfs &vfs, std::string_view root, bool fix) {
    STOK_PROFILE_ZONE("asset scan");
    const auto start = std::chrono::steady_clock::now();
    report_ = {};
    cookChecks_ = {};
    byGuid_.clear();
    byPath_.clear();
    report_.root = std::string(root);
    if (!report_.root.empty() && report_.root.back() == '/') {
        report_.root.pop_back();
    }
    report_.fix = fix;

    std::vector<AssetRecord> records;
    if (vfs.exists(report_.root)) {
        Walker walker(vfs, fix, report_);
        walker.walk(report_.root);
        records = walker.takeRecords();
    }

    // A GUID that two sources claim (a copied file with its .meta) belongs to neither: nothing is guessed or re-assigned.
    std::map<Guid, std::vector<size_t>> byGuid;
    for (size_t i = 0; i < records.size(); ++i) {
        byGuid[records[i].guid].push_back(i);
    }
    for (const auto &[guid, indices] : byGuid) {
        if (indices.size() > 1) {
            DuplicateGuid duplicate{guid, {}};
            for (const size_t index : indices) {
                duplicate.paths.push_back(records[index].path);
            }
            std::sort(duplicate.paths.begin(), duplicate.paths.end());
            STOK_LOG_ERROR(Asset, "duplicate guid {} used by {} sources, e.g. {}", guid.toString(), indices.size(),
                           duplicate.paths.front());
            report_.duplicates.push_back(std::move(duplicate));
        } else {
            report_.assets.push_back(std::move(records[indices.front()]));
        }
    }
    const auto byPath = [](const auto &a, const auto &b) { return a.path < b.path; };
    std::sort(report_.assets.begin(), report_.assets.end(), byPath);
    std::sort(report_.invalidMetas.begin(), report_.invalidMetas.end(), byPath);
    std::sort(report_.ioErrors.begin(), report_.ioErrors.end(), byPath);
    std::sort(report_.createdMetas.begin(), report_.createdMetas.end());
    std::sort(report_.missingMetas.begin(), report_.missingMetas.end());
    std::sort(report_.orphanMetas.begin(), report_.orphanMetas.end());

    for (size_t i = 0; i < report_.assets.size(); ++i) {
        byGuid_[report_.assets[i].guid] = i;
        byPath_[report_.assets[i].path] = i;
    }
    report_.scanMs = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
    STOK_LOG_INFO(Asset, "scanned {}: {} sources, {} assets, {} created, {} missing, {} orphan, {} duplicate, {} invalid ({:.1f} ms)",
                  report_.root, report_.sourceFiles, report_.assets.size(), report_.createdMetas.size(),
                  report_.missingMetas.size(), report_.orphanMetas.size(), report_.duplicates.size(),
                  report_.invalidMetas.size(), report_.scanMs);
    return report_;
}

const AssetRecord *AssetDatabase::find(Guid guid) const {
    const auto found = byGuid_.find(guid);
    return found == byGuid_.end() ? nullptr : &report_.assets[found->second];
}

const AssetRecord *AssetDatabase::findByPath(std::string_view path) const {
    const auto found = byPath_.find(path);
    return found == byPath_.end() ? nullptr : &report_.assets[found->second];
}

bool AssetDatabase::needsCook(const Vfs &vfs, Guid guid, std::string *reason, bool acceptFast) const {
    STOK_PROFILE_ZONE("asset needsCook");
    const auto answer = [&](bool stale, std::string why) {
        ++cookChecks_.checked;
        ++(stale ? cookChecks_.stale : cookChecks_.upToDate);
        if (reason != nullptr) {
            *reason = std::move(why);
        }
        return stale;
    };
    const AssetRecord *record = find(guid);
    if (record == nullptr) {
        return answer(false, "unknown guid, nothing to cook");
    }
    std::string error;
    const auto file = vfs.readFile(cookedPath(guid), &error);
    if (!file) {
        return answer(true, "not cooked yet");
    }
    const auto cooked = readCooked(*file, &error);
    if (!cooked) {
        return answer(true, "cooked file is invalid: " + error);
    }
    const CookedHeader &header = cooked->header;
    if (header.guid != guid) {
        return answer(true, "cooked file belongs to guid " + header.guid.toString());
    }
    if (header.type != record->type) {
        return answer(true, std::format("cooked as {}, source is a {}", assetTypeName(header.type), assetTypeName(record->type)));
    }
    if (header.importerVersion != cookedImporterVersion(record->type)) {
        return answer(true, std::format("cooked by importer version {}, current is {}", header.importerVersion,
                                        cookedImporterVersion(record->type)));
    }
    if (header.sourceHash != record->hash) {
        return answer(true, "source or settings changed since cooking");
    }
    if (header.quality == COOK_QUALITY_FAST && !acceptFast) {
        return answer(true, "cooked at fast (editor) quality, a full cook replaces it");
    }
    return answer(false, "up to date");
}

std::string ScanReport::toJson() const {
    Json json;
    json["schemaVersion"] = 1;
    json["root"] = root;
    json["fix"] = fix;
    json["ok"] = ok();
    json["stats"] = {{"sourceFiles", sourceFiles},
                     {"metaFiles", metaFiles},
                     {"assets", assets.size()},
                     {"createdMetas", createdMetas.size()},
                     {"missingMetas", missingMetas.size()},
                     {"orphanMetas", orphanMetas.size()},
                     {"duplicates", duplicates.size()},
                     {"invalidMetas", invalidMetas.size()},
                     {"ioErrors", ioErrors.size()},
                     {"bytesHashed", bytesHashed},
                     {"scanMs", scanMs}};
    json["assets"] = Json::array();
    for (const AssetRecord &asset : assets) {
        json["assets"].push_back({{"guid", asset.guid.toString()},
                                  {"path", asset.path},
                                  {"type", assetTypeName(asset.type)},
                                  {"importer", asset.importer},
                                  {"hash", hashText(asset.hash)}});
    }
    json["createdMetas"] = createdMetas;
    json["missingMetas"] = missingMetas;
    json["orphanMetas"] = orphanMetas;
    json["duplicates"] = Json::array();
    for (const DuplicateGuid &duplicate : duplicates) {
        json["duplicates"].push_back({{"guid", duplicate.guid.toString()}, {"paths", duplicate.paths}});
    }
    const auto issues = [](const std::vector<ScanIssue> &list) {
        Json array = Json::array();
        for (const ScanIssue &issue : list) {
            array.push_back({{"path", issue.path}, {"error", issue.message}});
        }
        return array;
    };
    json["invalidMetas"] = issues(invalidMetas);
    json["ioErrors"] = issues(ioErrors);
    return json.dump(2) + "\n";
}

} // namespace stok
