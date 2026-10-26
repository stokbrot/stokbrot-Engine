#include "stok/asset/model_loader.hpp"

#include "asset/asset_log.hpp"
#include "stok/asset/cooked_asset.hpp"
#include "stok/asset/material_asset.hpp"
#include "stok/asset/material_loader.hpp"
#include "stok/asset/texture_loader.hpp"
#include "stok/core/log.hpp"
#include "stok/core/profile.hpp"
#include "stok/core/vfs.hpp"

#include <algorithm>
#include <cstring>
#include <format>
#include <map>

namespace stok {

static_assert(sizeof(MeshVertex) == sizeof(ModelVertex) && offsetof(MeshVertex, normal) == offsetof(ModelVertex, normal) &&
                  offsetof(MeshVertex, uv) == offsetof(ModelVertex, uv) && offsetof(MeshVertex, tangent) == offsetof(ModelVertex, tangent),
              "the renderer's vertex is the cooked vertex");

namespace {

bool fail(std::string *error, std::string message) {
    if (error != nullptr) {
        *error = std::move(message);
    }
    return false;
}

} // namespace

std::optional<ModelData> loadCookedModel(Vfs &vfs, Guid guid, std::string *error) {
    STOK_PROFILE_ZONE("asset loadCookedModel");
    const std::string path = cookedPath(guid);
    std::string message;
    const std::optional<std::vector<uint8_t>> bytes = vfs.readFile(path, &message);
    if (!bytes) {
        fail(error, std::format("cannot read model {}: {} (run stok_cooker cook)", guid.toString(), message));
        return std::nullopt;
    }
    const std::optional<CookedAsset> cooked = readCooked(*bytes, &message);
    if (!cooked) {
        fail(error, std::format("model {}: {}", guid.toString(), message));
        return std::nullopt;
    }
    if (cooked->header.type != AssetType::Model || !(cooked->header.guid == guid)) {
        fail(error, std::format("{} does not hold the model {}", path, guid.toString()));
        return std::nullopt;
    }
    std::optional<ModelData> model = readModelPayload(cooked->payload, &message);
    if (!model) {
        fail(error, std::format("model {}: {}", guid.toString(), message));
    }
    return model;
}

void modelDebugColor(uint32_t materialSlot, float out[4]) {
    static const float PALETTE[6][3] = {{0.80f, 0.35f, 0.25f}, {0.30f, 0.65f, 0.35f}, {0.30f, 0.45f, 0.85f},
                                        {0.85f, 0.75f, 0.25f}, {0.65f, 0.35f, 0.80f}, {0.30f, 0.75f, 0.75f}};
    if (materialSlot == MODEL_NO_MATERIAL) {
        std::fill(out, out + 3, 0.7f);
    } else {
        std::copy(PALETTE[materialSlot % 6], PALETTE[materialSlot % 6] + 3, out);
    }
    out[3] = 1.0f;
}

bool uploadModel(Renderer &renderer, const ModelData &model, const std::string &name, UploadedModel *out, std::string *error, bool lightmapUvs) {
    STOK_PROFILE_ZONE("asset uploadModel");
    MeshData data;
    data.vertices.resize(model.vertices.size());
    std::memcpy(data.vertices.data(), model.vertices.data(), model.vertices.size() * sizeof(ModelVertex));
    data.indices = model.indices;
    if (!model.skin.empty()) {
        data.skin.resize(model.skin.size());
        std::memcpy(data.skin.data(), model.skin.data(), model.skin.size() * sizeof(MeshSkinVertex));
    }
    if (lightmapUvs && model.hasLightmapUvs()) {
        data.lightmapUvs.resize(model.lightmapUvs.size());
        std::memcpy(data.lightmapUvs.data(), model.lightmapUvs.data(), model.lightmapUvs.size() * sizeof(MeshLightmapUv));
    }
    UploadedModel result;
    if (model.skinned()) {
        auto skinOnly = std::make_shared<ModelData>();
        skinOnly->joints = model.joints;
        skinOnly->clips = model.clips;
        result.skinModel = std::move(skinOnly);
    }
    std::string message;
    result.mesh = renderer.createMesh(data, name, &message);
    if (result.mesh.isNull()) {
        return fail(error, message);
    }
    std::map<uint32_t, MaterialHandle> slotMaterials; // one debug material per material slot, shared by its draws
    for (const ModelInstance &instance : model.instances) {
        const ModelMesh &mesh = model.meshes[instance.meshIndex];
        for (uint32_t s = 0; s < mesh.submeshCount; ++s) {
            const size_t submeshIndex = mesh.firstSubmesh + s;
            const ModelSubmesh &submesh = model.submeshes[submeshIndex];
            const ModelLod &lod = model.lod(submeshIndex, 0);
            MaterialHandle &material = slotMaterials[submesh.materialSlot];
            if (material.isNull()) {
                MaterialDesc desc;
                modelDebugColor(submesh.materialSlot, desc.baseColor);
                material = renderer.createMaterial(desc, std::format("{}.slot{}", name, submesh.materialSlot), &message);
                if (material.isNull()) {
                    destroyModel(renderer, result);
                    return fail(error, message);
                }
                result.materials.push_back(material);
            }
            MeshDraw draw;
            draw.mesh = result.mesh;
            draw.material = material;
            std::memcpy(draw.model, instance.world, sizeof(draw.model));
            draw.firstIndex = lod.firstIndex;
            draw.indexCount = lod.indexCount;
            // Task 10.5: the coarser levels; the cooker's error is relative to the submesh's largest extent
            const float extent = std::max({submesh.bounds.max[0] - submesh.bounds.min[0], submesh.bounds.max[1] - submesh.bounds.min[1],
                                           submesh.bounds.max[2] - submesh.bounds.min[2]});
            for (uint32_t level = 1; level < model.lodCount && level <= MESH_MAX_EXTRA_LODS; ++level) {
                const ModelLod &coarse = model.lod(submeshIndex, level);
                draw.lods[draw.lodCount++] = {coarse.firstIndex, coarse.indexCount, coarse.error * extent};
            }
            draw.vertexOffset = static_cast<int32_t>(submesh.vertexOffset);
            result.draws.push_back(draw);
            result.drawMaterialSlots.push_back(submesh.materialSlot);
        }
    }
    *out = std::move(result);
    return true;
}

void applyModelMaterials(Renderer &renderer, Vfs &vfs, Guid modelGuid, UploadedModel *model, int *loadedMaterials, int *missingMaterials) {
    STOK_PROFILE_ZONE("asset applyModelMaterials");
    std::map<uint32_t, bool> tried; // by material slot
    std::map<std::pair<uint64_t, uint64_t>, TextureHandle> textures; // by texture GUID; a texture shared by two slots is uploaded once
    int loaded = 0, missing = 0;
    for (size_t i = 0; i < model->draws.size(); ++i) {
        const uint32_t slot = model->drawMaterialSlots[i];
        if (slot == MODEL_NO_MATERIAL || !tried.emplace(slot, true).second) {
            continue;
        }
        MaterialData material;
        std::string error;
        if (!loadCookedMaterial(vfs, modelMaterialGuid(modelGuid, slot), &material, &error)) {
            ++missing;
            STOK_LOG_WARN(Asset, "material slot {} of model {} keeps its debug colour: {}", slot, modelGuid.toString(), error);
            continue;
        }
        ++loaded;
        TextureHandle slotTextures[MATERIAL_TEXTURE_COUNT];
        for (size_t t = 0; t < MATERIAL_TEXTURE_COUNT; ++t) {
            const Guid textureGuid = material.textures[t];
            if (textureGuid.isNull()) {
                continue;
            }
            const auto key = std::make_pair(textureGuid.high, textureGuid.low);
            if (const auto found = textures.find(key); found != textures.end()) {
                slotTextures[t] = found->second;
                continue;
            }
            TextureData data;
            if (!loadCookedTexture(vfs, textureGuid, &data, &error)) {
                STOK_LOG_WARN(Asset, "material slot {} of model {}: {}", slot, modelGuid.toString(), error);
                continue;
            }
            const TextureHandle texture = renderer.createTexture(data, "material." + textureGuid.toString(), &error);
            if (texture.isNull()) {
                STOK_LOG_WARN(Asset, "material slot {} of model {}: {}", slot, modelGuid.toString(), error);
                continue;
            }
            model->textures.push_back(texture);
            textures.emplace(key, texture);
            slotTextures[t] = texture;
        }
        if (!renderer.updateMaterial(model->draws[i].material, makeMaterialDesc(material, slotTextures), &error)) {
            STOK_LOG_WARN(Asset, "material slot {} of model {} keeps its debug colour: {}", slot, modelGuid.toString(), error);
        }
    }
    if (loadedMaterials != nullptr) {
        *loadedMaterials = loaded;
    }
    if (missingMaterials != nullptr) {
        *missingMaterials = missing;
    }
}

void destroyModel(Renderer &renderer, UploadedModel &model) {
    for (const MaterialHandle material : model.materials) { // before the textures they use
        renderer.destroyMaterial(material);
    }
    for (const TextureHandle texture : model.textures) {
        renderer.destroyTexture(texture);
    }
    renderer.destroyMesh(model.mesh);
    model = {};
}

} // namespace stok
