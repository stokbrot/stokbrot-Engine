#include "cook.hpp"

#include "cooker_log.hpp"
#include "importers/material_importer.hpp"
#include "stok/asset/cooked_asset.hpp"
#include "stok/asset/material_asset.hpp"
#include "stok/asset/model_asset.hpp"
#include "stok/asset/texture_asset.hpp"
#include "stok/core/profile.hpp"
#include "stok/core/vfs.hpp"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <mutex>
#include <thread>

namespace stok {

namespace {

double msSince(std::chrono::steady_clock::time_point start) {
    return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
}

bool writeAsset(Vfs &vfs, AssetType type, Guid guid, uint64_t sourceHash, const std::vector<uint8_t> &payload, std::string *error,
                uint8_t quality = COOK_QUALITY_FULL) {
    CookedHeader header;
    header.quality = quality;
    header.type = type;
    header.typeVersion = cookedTypeVersion(type);
    header.importerVersion = cookedImporterVersion(type);
    header.guid = guid;
    header.sourceHash = sourceHash;
    return writeCookedFile(vfs, header, payload, error);
}

// Serializes the progress calls and carries the options through the cook of one asset.
struct CookContext {
    const CookOptions &options;
    std::mutex mutex;
    void report(const CookProgress &progress) {
        if (options.progress) {
            std::lock_guard lock(mutex);
            options.progress(progress);
        }
    }
};

uint8_t textureQuality(const CookOptions &options, const TextureImportStats &stats) {
    return options.fast && std::max(stats.sourceWidth, stats.sourceHeight) > FAST_TEXTURE_MAX_SIZE ? COOK_QUALITY_FAST : COOK_QUALITY_FULL;
}

void cookModel(Vfs &vfs, const AssetRecord &record, CookEntry &entry, CookContext &context, int64_t index, int64_t total) {
    const CookOptions &options = context.options;
    ModelImportSettings settings;
    std::string error;
    if (!ModelImportSettings::parse(record.settings, &settings, &error)) {
        entry.status = CookStatus::Failed;
        entry.message = error;
        return;
    }
    ModelData model;
    ModelImportStats stats;
    ModelMaterials materials;
    if (!importModel(vfs, record.path, settings, &model, &stats, &error, &materials, record.guid)) {
        entry.status = CookStatus::Failed;
        entry.message = error;
        return;
    }
    // the sub-assets first, the model last: a model file that exists is complete.
    // The textures are the cost (BC7 on the CPU): several at once, each on one thread, bounded by cores - 1 so the machine stays usable.
    const int64_t imageCount = static_cast<int64_t>(materials.images.size());
    context.report({CookProgress::Event::Asset, index, total, 0, imageCount, record.path});
    const uint32_t cores = std::max(1u, std::thread::hardware_concurrency());
    const uint32_t workerLimit = options.workers != 0 ? options.workers : std::max(1u, cores - 1);
    const uint32_t workerCount = static_cast<uint32_t>(std::max<int64_t>(1, std::min<int64_t>(workerLimit, imageCount)));
    const uint32_t threadsPerTexture = imageCount <= 1 ? workerLimit : 1; // a lone texture gets all the threads
    std::atomic<int64_t> next{0}, done{0};
    std::atomic<bool> anyFast{false}, failed{false};
    std::mutex resultMutex; // guards the vfs writes and the first error
    std::string firstError;
    const auto work = [&] {
        for (int64_t i = next++; i < imageCount && !failed; i = next++) {
            const ModelImageJob &job = materials.images[static_cast<size_t>(i)];
            TextureImportSettings textureSettings;
            textureSettings.kind = job.kind;
            textureSettings.maxSize = options.fast ? FAST_TEXTURE_MAX_SIZE : 0;
            textureSettings.threads = threadsPerTexture;
            TextureAssetInfo info;
            std::vector<uint8_t> chain;
            TextureImportStats textureStats;
            std::string textureError;
            bool ok = importTextureBytes(job.bytes, job.name, textureSettings, false, &info, &chain, &textureStats, &textureError);
            if (ok) {
                const uint8_t quality = textureQuality(options, textureStats);
                if (quality == COOK_QUALITY_FAST) {
                    anyFast = true;
                }
                const std::vector<uint8_t> payload = writeTexturePayload(info, chain);
                std::lock_guard lock(resultMutex);
                ok = writeAsset(vfs, AssetType::Texture, job.guid, record.hash, payload, &textureError, quality);
            }
            if (!ok) {
                std::lock_guard lock(resultMutex);
                if (!failed.exchange(true)) {
                    firstError = textureError;
                }
                return;
            }
            if (options.testDelayMs != 0) {
                std::this_thread::sleep_for(std::chrono::milliseconds(options.testDelayMs));
            }
            context.report({CookProgress::Event::Texture, index, total, ++done, imageCount, record.path});
        }
    };
    {
        std::vector<std::jthread> threads;
        for (uint32_t t = 1; t < workerCount; ++t) {
            threads.emplace_back(work);
        }
        work();
    }
    if (failed) {
        entry.status = CookStatus::Failed;
        entry.message = firstError;
        return;
    }
    entry.subTextures = done;
    for (size_t i = 0; i < materials.materials.size(); ++i) {
        if (!writeAsset(vfs, AssetType::Material, modelMaterialGuid(record.guid, static_cast<uint32_t>(i)), record.hash,
                        writeMaterialPayload(materials.materials[i]), &error)) {
            entry.status = CookStatus::Failed;
            entry.message = error;
            return;
        }
        ++entry.subMaterials;
    }
    const std::vector<uint8_t> payload = writeModelPayload(model);
    if (!writeAsset(vfs, AssetType::Model, record.guid, record.hash, payload, &error, anyFast ? COOK_QUALITY_FAST : COOK_QUALITY_FULL)) {
        entry.status = CookStatus::Failed;
        entry.message = error;
        return;
    }
    entry.status = CookStatus::Cooked;
    entry.cookedBytes = COOKED_HEADER_SIZE + payload.size();
    entry.model = stats;
}

void cookMaterial(Vfs &vfs, const AssetRecord &record, CookEntry &entry) {
    MaterialData material;
    std::string error;
    if (!importMaterial(vfs, record.path, &material, &error)) {
        entry.status = CookStatus::Failed;
        entry.message = error;
        return;
    }
    const std::vector<uint8_t> payload = writeMaterialPayload(material);
    if (!writeAsset(vfs, AssetType::Material, record.guid, record.hash, payload, &error)) {
        entry.status = CookStatus::Failed;
        entry.message = error;
        return;
    }
    entry.status = CookStatus::Cooked;
    entry.cookedBytes = COOKED_HEADER_SIZE + payload.size();
}

void cookTexture(Vfs &vfs, const AssetRecord &record, CookEntry &entry, const CookOptions &options) {
    TextureImportSettings settings;
    std::string error;
    if (!TextureImportSettings::parse(record.settings, &settings, &error)) {
        entry.status = CookStatus::Failed;
        entry.message = error;
        return;
    }
    settings.maxSize = options.fast ? FAST_TEXTURE_MAX_SIZE : 0;
    settings.threads = std::max(1u, std::thread::hardware_concurrency() - 1);
    TextureAssetInfo info;
    std::vector<uint8_t> chain;
    TextureImportStats stats;
    if (!importTexture(vfs, record.path, settings, !options.fast, &info, &chain, &stats, &error)) {
        entry.status = CookStatus::Failed;
        entry.message = error;
        return;
    }
    const std::vector<uint8_t> payload = writeTexturePayload(info, chain);
    CookedHeader header;
    header.type = AssetType::Texture;
    header.typeVersion = cookedTypeVersion(AssetType::Texture);
    header.importerVersion = cookedImporterVersion(AssetType::Texture);
    header.guid = record.guid;
    header.sourceHash = record.hash;
    header.quality = textureQuality(options, stats);
    if (!writeCookedFile(vfs, header, payload, &error)) {
        entry.status = CookStatus::Failed;
        entry.message = error;
        return;
    }
    entry.status = CookStatus::Cooked;
    entry.cookedBytes = COOKED_HEADER_SIZE + payload.size();
    entry.texture = stats;
}

} // namespace

const char *cookStatusName(CookStatus status) {
    switch (status) {
    case CookStatus::Cooked: return "cooked";
    case CookStatus::UpToDate: return "upToDate";
    case CookStatus::Skipped: return "skipped";
    case CookStatus::Failed: return "failed";
    }
    return "failed";
}

CookReport cookAssets(Vfs &vfs, const AssetDatabase &database, std::optional<Guid> only, bool force) {
    CookOptions options;
    options.only = only;
    options.force = force;
    return cookAssets(vfs, database, options);
}

CookReport cookAssets(Vfs &vfs, const AssetDatabase &database, const CookOptions &options) {
    STOK_PROFILE_ZONE("cook assets");
    const auto started = std::chrono::steady_clock::now();
    CookReport report;

    std::vector<const AssetRecord *> work;
    if (options.only) {
        const AssetRecord *record = database.find(*options.only);
        if (record == nullptr) {
            CookEntry entry;
            entry.guid = *options.only;
            entry.status = CookStatus::Failed;
            entry.message = "no asset with this guid";
            report.entries.push_back(entry);
        } else {
            work.push_back(record);
        }
    } else {
        for (const AssetRecord &record : database.report().assets) {
            work.push_back(&record);
        }
    }

    // what is stale, for the progress numbers; a fast cook accepts a fast file, a full cook replaces it
    std::vector<bool> stale(work.size());
    int64_t staleCount = 0;
    for (size_t i = 0; i < work.size(); ++i) {
        stale[i] = options.force || database.needsCook(vfs, work[i]->guid, nullptr, options.fast);
        staleCount += stale[i] ? 1 : 0;
    }
    CookContext context{options};
    context.report({CookProgress::Event::Begin, 0, staleCount, 0, 0, {}});
    int64_t staleIndex = 0;

    for (size_t workIndex = 0; workIndex < work.size(); ++workIndex) {
        const AssetRecord *record = work[workIndex];
        CookEntry entry;
        entry.guid = record->guid;
        entry.path = record->path;
        entry.type = record->type;
        const auto assetStarted = std::chrono::steady_clock::now();
        if (!stale[workIndex]) {
            entry.status = CookStatus::UpToDate;
            database.needsCook(vfs, record->guid, &entry.message, options.fast);
        } else {
            ++staleIndex;
            if (record->type != AssetType::Model) {
                context.report({CookProgress::Event::Asset, staleIndex, staleCount, 0, 0, record->path});
            }
            if (record->type == AssetType::Model) {
                cookModel(vfs, *record, entry, context, staleIndex, staleCount);
            } else if (record->type == AssetType::Material) {
                cookMaterial(vfs, *record, entry);
            } else {
                cookTexture(vfs, *record, entry, options);
            }
        }
        entry.ms = msSince(assetStarted);
        if (entry.status == CookStatus::Failed) {
            STOK_LOG_ERROR(Cooker, "cooking {} failed: {}", entry.path, entry.message);
        }
        report.entries.push_back(std::move(entry));
    }

    for (const CookEntry &entry : report.entries) {
        switch (entry.status) {
        case CookStatus::Cooked: ++report.cooked; break;
        case CookStatus::UpToDate: ++report.upToDate; break;
        case CookStatus::Skipped: ++report.skipped; break;
        case CookStatus::Failed: ++report.failed; break;
        }
    }
    report.totalMs = msSince(started);
    return report;
}

std::string CookReport::toJson() const {
    nlohmann::json json;
    json["schemaVersion"] = 1;
    json["ok"] = ok();
    json["cooked"] = cooked;
    json["upToDate"] = upToDate;
    json["skipped"] = skipped;
    json["failed"] = failed;
    json["totalMs"] = totalMs;
    json["assets"] = nlohmann::json::array();
    for (const CookEntry &entry : entries) {
        nlohmann::json item;
        item["guid"] = entry.guid.toString();
        item["path"] = entry.path;
        item["type"] = assetTypeName(entry.type);
        item["status"] = cookStatusName(entry.status);
        item["message"] = entry.message;
        item["ms"] = entry.ms;
        if (entry.status == CookStatus::Cooked) {
            item["cookedBytes"] = entry.cookedBytes;
        }
        if (entry.model) {
            const ModelImportStats &s = *entry.model;
            nlohmann::json lods = nlohmann::json::array();
            for (int64_t level = 0; level < MODEL_MAX_LODS && s.trianglesPerLod[level] != 0; ++level) {
                lods.push_back(s.trianglesPerLod[level]);
            }
            item["model"] = {{"meshes", s.meshes},
                             {"submeshes", s.submeshes},
                             {"instances", s.instances},
                             {"sourceVertices", s.sourceVertices},
                             {"vertices", s.vertices},
                             {"trianglesPerLod", lods},
                             {"generatedNormals", s.generatedNormals},
                             {"missingTangents", s.missingTangents},
                             {"lightmapCharts", s.lightmapCharts},
                             {"lightmapSplitVertices", s.lightmapSplitVertices},
                             {"lightmapWidth", s.lightmapWidth},
                             {"lightmapHeight", s.lightmapHeight},
                             {"lightmapMs", s.lightmapMs},
                             {"importMs", s.importMs}};
        }
        if (entry.subMaterials != 0 || entry.subTextures != 0) {
            item["subAssets"] = {{"materials", entry.subMaterials}, {"textures", entry.subTextures}};
        }
        if (entry.texture) {
            const TextureImportStats &s = *entry.texture;
            nlohmann::json texture = {{"kind", textureKindName(s.kind)},
                                      {"format", gpuFormatName(s.format)},
                                      {"sourceWidth", s.sourceWidth},
                                      {"sourceHeight", s.sourceHeight},
                                      {"width", s.width},
                                      {"height", s.height},
                                      {"mipLevels", s.mipLevels},
                                      {"chainBytes", s.chainBytes},
                                      {"decodeMs", s.decodeMs},
                                      {"mipMs", s.mipMs},
                                      {"compressMs", s.compressMs},
                                      {"importMs", s.importMs}};
            if (s.measured) {
                texture["maxError"] = s.maxError;
                if (std::isfinite(s.psnrDb)) {
                    texture["psnrDb"] = s.psnrDb;
                } else {
                    texture["psnrDb"] = nullptr; // an exact copy
                }
            }
            item["texture"] = std::move(texture);
        }
        json["assets"].push_back(std::move(item));
    }
    return json.dump(2) + "\n";
}

} // namespace stok
