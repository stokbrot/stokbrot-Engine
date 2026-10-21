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

#include <chrono>
#include <cmath>

namespace stok {

namespace {

double msSince(std::chrono::steady_clock::time_point start) {
    return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
}

bool writeAsset(Vfs &vfs, AssetType type, Guid guid, uint64_t sourceHash, const std::vector<uint8_t> &payload, std::string *error) {
    CookedHeader header;
    header.type = type;
    header.typeVersion = cookedTypeVersion(type);
    header.importerVersion = cookedImporterVersion(type);
    header.guid = guid;
    header.sourceHash = sourceHash;
    return writeCookedFile(vfs, header, payload, error);
}

void cookModel(Vfs &vfs, const AssetRecord &record, CookEntry &entry) {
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
    // the sub-assets first, the model last: a model file that exists is complete
    for (const ModelImageJob &job : materials.images) {
        TextureImportSettings textureSettings;
        textureSettings.kind = job.kind;
        TextureAssetInfo info;
        std::vector<uint8_t> chain;
        if (!importTextureBytes(job.bytes, job.name, textureSettings, false, &info, &chain, nullptr, &error) ||
            !writeAsset(vfs, AssetType::Texture, job.guid, record.hash, writeTexturePayload(info, chain), &error)) {
            entry.status = CookStatus::Failed;
            entry.message = error;
            return;
        }
        ++entry.subTextures;
    }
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
    if (!writeAsset(vfs, AssetType::Model, record.guid, record.hash, payload, &error)) {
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

void cookTexture(Vfs &vfs, const AssetRecord &record, CookEntry &entry) {
    TextureImportSettings settings;
    std::string error;
    if (!TextureImportSettings::parse(record.settings, &settings, &error)) {
        entry.status = CookStatus::Failed;
        entry.message = error;
        return;
    }
    TextureAssetInfo info;
    std::vector<uint8_t> chain;
    TextureImportStats stats;
    if (!importTexture(vfs, record.path, settings, true, &info, &chain, &stats, &error)) {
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
    STOK_PROFILE_ZONE("cook assets");
    const auto started = std::chrono::steady_clock::now();
    CookReport report;

    std::vector<const AssetRecord *> work;
    if (only) {
        const AssetRecord *record = database.find(*only);
        if (record == nullptr) {
            CookEntry entry;
            entry.guid = *only;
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

    for (const AssetRecord *record : work) {
        CookEntry entry;
        entry.guid = record->guid;
        entry.path = record->path;
        entry.type = record->type;
        const auto assetStarted = std::chrono::steady_clock::now();
        if (std::string reason; !force && !database.needsCook(vfs, record->guid, &reason)) {
            entry.status = CookStatus::UpToDate;
            entry.message = reason;
        } else if (record->type == AssetType::Model) {
            cookModel(vfs, *record, entry);
        } else if (record->type == AssetType::Material) {
            cookMaterial(vfs, *record, entry);
        } else {
            cookTexture(vfs, *record, entry);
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
