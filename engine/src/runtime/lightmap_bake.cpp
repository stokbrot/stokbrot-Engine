#include "stok/runtime/lightmap_bake.hpp"

#include "stok/asset/cooker_process.hpp"
#include "stok/asset/material_asset.hpp"
#include "stok/asset/material_loader.hpp"
#include "stok/asset/model_asset.hpp"
#include "stok/asset/model_loader.hpp"
#include "stok/asset/texture_loader.hpp"
#include "stok/core/guid.hpp"
#include "stok/core/log.hpp"
#include "stok/core/profile.hpp"
#include "stok/core/vfs.hpp"
#include "stok/scene/components.hpp"

#include <glm/glm.hpp>
#include <glm/gtc/matrix_inverse.hpp>
#include <nlohmann/json.hpp>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <deque>
#include <format>
#include <fstream>
#include <map>
#include <unordered_map>

namespace fs = std::filesystem;

STOK_DEFINE_LOG_CATEGORY(LightmapRuntimeLog, "lightmap")

namespace stok {

namespace {

bool fail(std::string *error, const std::string &message) {
    if (error != nullptr) {
        *error = message;
    }
    STOK_LOG_ERROR(LightmapRuntimeLog, "{}", message);
    return false;
}

std::string forwardSlashes(const fs::path &path) {
    std::string text = path.generic_string();
    return text;
}

struct Collected {
    Entity entity = entt::null;
    Guid model;
    glm::mat4 world{1.0f};
    std::shared_ptr<const ModelData> data;
    int32_t instance = -1; // into LightmapBakeInput::instances
};

// The pieces of a cooked material the baker needs; cached per (model, slot).
struct MaterialCache {
    Vfs &vfs;
    LightmapBakeInput &input;
    std::deque<TextureData> textureStore;
    std::unordered_map<Guid, int32_t> textureIndex; // by texture GUID
    std::map<std::pair<Guid, uint32_t>, uint32_t> materialIndex;

    int32_t texture(Guid guid) {
        if (guid.isNull()) {
            return -1;
        }
        if (const auto it = textureIndex.find(guid); it != textureIndex.end()) {
            return it->second;
        }
        int32_t result = -1;
        std::string error;
        TextureData data;
        if (loadCookedTexture(vfs, guid, &data, &error)) {
            textureStore.push_back(std::move(data));
            input.textures.push_back(&textureStore.back());
            result = static_cast<int32_t>(input.textures.size() - 1);
        }
        if (result < 0) {
            STOK_LOG_WARN(LightmapRuntimeLog,
                          "base colour texture {} cannot be read ({}): its surfaces bake as their "
                          "colour factor",
                          guid.toString(), error);
        }
        textureIndex[guid] = result;
        return result;
    }

    uint32_t material(Guid model, uint32_t slot) {
        const auto key = std::make_pair(model, slot);
        if (const auto it = materialIndex.find(key); it != materialIndex.end()) {
            return it->second;
        }
        LightmapBakeMaterial result; // white when the slot has no material or it cannot be read
        if (slot != MODEL_NO_MATERIAL) {
            const Guid guid = modelMaterialGuid(model, slot);
            std::string error;
            MaterialData data;
            if (loadCookedMaterial(vfs, guid, &data, &error)) {
                for (int c = 0; c < 3; ++c) {
                    result.baseColor[c] = data.baseColorFactor[c];
                    result.emissive[c] = data.emissiveFactor[c];
                }
                result.texture =
                    texture(data.textures[static_cast<size_t>(MaterialTexture::BaseColor)]);
            }
        }
        input.materials.push_back(result);
        const uint32_t index = static_cast<uint32_t>(input.materials.size() - 1);
        materialIndex[key] = index;
        return index;
    }
};

bool runCooker(const SceneLightmapBakeOptions &options, const std::vector<std::string> &extra,
               const char *what, std::string *error) {
    if (options.cookerPath.empty()) {
        return true;
    }
    std::vector<std::string> arguments = {"cook", "--project", options.projectRoot.string()};
    arguments.insert(arguments.end(), extra.begin(), extra.end());
    int exitCode = -1;
    std::string output;
    if (!runCookerProcess(options.cookerPath, arguments, &exitCode, &output)) {
        return fail(error, std::format("cannot start the cooker {} ({})",
                                       options.cookerPath.string(), what));
    }
    if (exitCode != 0) {
        return fail(
            error, std::format("the cooker failed ({}), exit code {}: {}", what, exitCode, output));
    }
    return true;
}

bool writeFile(const fs::path &path, const std::string &bytes, std::string *error) {
    std::error_code ec;
    fs::create_directories(path.parent_path(), ec);
    std::ofstream file(path, std::ios::binary | std::ios::trunc);
    file.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
    if (!file) {
        return fail(error, "cannot write " + path.string());
    }
    return true;
}

} // namespace

std::string encodeRadianceHdr(uint32_t width, uint32_t height, const std::vector<float> &rgb) {
    std::string out =
        std::format("#?RADIANCE\nFORMAT=32-bit_rle_rgbe\n\n-Y {} +X {}\n", height, width);
    out.reserve(out.size() + 4ull * width * height);
    for (size_t i = 0; i < static_cast<size_t>(width) * height; ++i) {
        const float r = std::max(0.0f, rgb[3 * i]), g = std::max(0.0f, rgb[3 * i + 1]),
                    b = std::max(0.0f, rgb[3 * i + 2]);
        const float largest = std::max({r, g, b});
        uint8_t pixel[4] = {0, 0, 0, 0};
        if (largest > 1e-32f && std::isfinite(largest)) {
            int exponent = 0;
            const float scale = std::frexp(largest, &exponent) * 256.0f / largest;
            pixel[0] = static_cast<uint8_t>(std::min(255.0f, r * scale));
            pixel[1] = static_cast<uint8_t>(std::min(255.0f, g * scale));
            pixel[2] = static_cast<uint8_t>(std::min(255.0f, b * scale));
            pixel[3] = static_cast<uint8_t>(std::clamp(exponent + 128, 0, 255));
        }
        out.append(reinterpret_cast<const char *>(pixel), 4);
    }
    return out;
}

bool bakeSceneLightmaps(GpuDevice &device, Vfs &vfs, World &world,
                        const SceneLightmapBakeOptions &options, SceneLightmapBakeReport *report,
                        std::string *error) {
    STOK_PROFILE_ZONE("bake scene lightmaps");
    *report = {};
    entt::registry &reg = world.registry();
    for (auto [entity, renderer] : reg.view<MeshRenderer>().each()) {
        renderer.lightmap = -1;
        renderer.lightmapScaleOffset = glm::vec4(1.0f, 1.0f, 0.0f, 0.0f);
    }
    if (!runCooker(options, {}, "the project", error)) {
        return false;
    }

    LightmapBakeInput input;
    input.settings = options.settings;
    input.environment = options.environment;
    MaterialCache cache{vfs, input, {}, {}, {}};

    // --- the static meshes
    // ----------------------------------------------------------------------------------------------------------------
    std::vector<Collected> receivers;
    std::unordered_map<Guid, std::shared_ptr<const ModelData>> models;
    auto modelOf = [&](Guid guid) -> std::shared_ptr<const ModelData> {
        if (const auto it = models.find(guid); it != models.end()) {
            return it->second;
        }
        std::string loadError;
        std::optional<ModelData> data = loadCookedModel(vfs, guid, &loadError);
        if (!data) {
            STOK_LOG_WARN(LightmapRuntimeLog, "model {} is not usable for the bake: {}",
                          guid.toString(), loadError);
        }
        std::shared_ptr<const ModelData> shared =
            data ? std::make_shared<const ModelData>(std::move(*data)) : nullptr;
        models[guid] = shared;
        return shared;
    };
    std::vector<Collected> collected;
    for (auto [entity, renderer, wt] : reg.view<MeshRenderer, WorldTransform>().each()) {
        if (!reg.all_of<Static>(entity) || renderer.shadowOnly || renderer.ownerOnly ||
            renderer.model.isNull()) {
            continue;
        }
        const auto data = modelOf(renderer.model);
        if (!data || data->skinned()) {
            continue;
        }
        Collected item;
        item.entity = entity;
        item.model = renderer.model;
        item.world = wt.world;
        item.data = data;
        if (data->hasLightmapUvs() && data->lightmapWidth > 0 && data->lightmapHeight > 0) {
            const float scale =
                (glm::length(glm::vec3(wt.world[0])) + glm::length(glm::vec3(wt.world[1])) +
                 glm::length(glm::vec3(wt.world[2]))) /
                3.0f;
            const float factor = std::max(0.01f, scale) * static_cast<float>(options.texelDensity);
            LightmapBakeInstance instance;
            instance.width =
                std::max<uint32_t>(4, static_cast<uint32_t>(std::lround(
                                          static_cast<float>(data->lightmapWidth) * factor)));
            instance.height =
                std::max<uint32_t>(4, static_cast<uint32_t>(std::lround(
                                          static_cast<float>(data->lightmapHeight) * factor)));
            input.instances.push_back(instance);
            item.instance = static_cast<int32_t>(input.instances.size() - 1);
        } else {
            ++report->occluders;
        }
        collected.push_back(std::move(item));
    }
    if (input.instances.empty()) {
        return fail(error, "no static MeshRenderer has a model with lightmap UVs: tag the entities "
                           "Static and cook the models with lightmapTexelsPerMeter > 0");
    }
    for (const Collected &item : collected) {
        const ModelData &model = *item.data;
        for (const ModelInstance &placement : model.instances) {
            glm::mat4 local;
            std::memcpy(&local[0][0], placement.world, sizeof(placement.world));
            const glm::mat4 world4 = item.world * local;
            const glm::mat3 normalMatrix = glm::inverseTranspose(glm::mat3(world4));
            if (placement.meshIndex >= model.meshes.size()) {
                continue;
            }
            const ModelMesh &mesh = model.meshes[placement.meshIndex];
            for (uint32_t s = 0; s < mesh.submeshCount; ++s) {
                const size_t submeshIndex = mesh.firstSubmesh + s;
                const ModelSubmesh &submesh = model.submeshes[submeshIndex];
                const ModelLod &lod = model.lod(submeshIndex, 0);
                LightmapBakeGeometry geometry;
                geometry.instance = item.instance;
                geometry.material = cache.material(item.model, submesh.materialSlot);
                geometry.positions.reserve(3ull * submesh.vertexCount);
                geometry.normals.reserve(3ull * submesh.vertexCount);
                geometry.uv0.reserve(2ull * submesh.vertexCount);
                for (uint32_t v = 0; v < submesh.vertexCount; ++v) {
                    const ModelVertex &vertex = model.vertices[submesh.vertexOffset + v];
                    const glm::vec3 p =
                        glm::vec3(world4 * glm::vec4(vertex.position[0], vertex.position[1],
                                                     vertex.position[2], 1.0f));
                    glm::vec3 n = normalMatrix *
                                  glm::vec3(vertex.normal[0], vertex.normal[1], vertex.normal[2]);
                    n = glm::dot(n, n) > 1e-20f ? glm::normalize(n) : glm::vec3(0, 1, 0);
                    geometry.positions.insert(geometry.positions.end(), {p.x, p.y, p.z});
                    geometry.normals.insert(geometry.normals.end(), {n.x, n.y, n.z});
                    geometry.uv0.insert(geometry.uv0.end(), {vertex.uv[0], vertex.uv[1]});
                    if (item.instance >= 0 && model.hasLightmapUvs()) {
                        const ModelLightmapUv &uv = model.lightmapUvs[submesh.vertexOffset + v];
                        geometry.uv1.insert(geometry.uv1.end(), {uv.uv[0], uv.uv[1]});
                    }
                }
                geometry.indices.assign(model.indices.begin() + lod.firstIndex,
                                        model.indices.begin() + lod.firstIndex + lod.indexCount);
                input.geometries.push_back(std::move(geometry));
            }
        }
    }
    for (auto [entity, component, wt] : reg.view<LightComponent, WorldTransform>().each()) {
        RenderLight light;
        light.type = component.kind == LightKind::Directional ? LightType::Directional
                     : component.kind == LightKind::Spot      ? LightType::Spot
                                                              : LightType::Point;
        const glm::vec3 position(wt.world[3]);
        const glm::vec3 direction =
            glm::normalize(glm::vec3(wt.world * glm::vec4(0.0f, 0.0f, -1.0f, 0.0f)));
        std::memcpy(light.position, &position[0], sizeof(light.position));
        std::memcpy(light.direction, &direction[0], sizeof(light.direction));
        std::memcpy(light.color, &component.color[0], sizeof(light.color));
        light.intensity = component.intensity;
        light.range = component.range;
        input.lights.push_back(light);
    }
    report->lights = static_cast<int64_t>(input.lights.size());
    STOK_LOG_INFO(
        LightmapRuntimeLog,
        "bake input: {} receiver(s), {} occluder(s), {} geometries, {} material(s), {} light(s)",
        input.instances.size(), report->occluders, input.geometries.size(), input.materials.size(),
        input.lights.size());

    LightmapBakeResult result;
    if (!bakeLightmaps(device, vfs, input, &result, error)) {
        return false;
    }
    report->stats = result.stats;

    // --- write the atlases as texture assets
    // ---------------------------------------------------------------------------------------------------
    const std::string sceneName = options.scenePath.stem().string();
    const fs::path folder = options.projectRoot / "assets" / "lightmaps" / sceneName;
    std::error_code ec;
    fs::remove_all(folder, ec);
    nlohmann::json sidecar;
    sidecar["format"] = "stok.lightmaps";
    sidecar["version"] = 1;
    sidecar["scene"] = forwardSlashes(fs::relative(options.scenePath, options.projectRoot, ec));
    sidecar["encoding"] = "V = E / pi, linear, BC6H (cooked from an RGBE .hdr); lit = albedo * V";
    sidecar["samples"] = options.settings.samples;
    sidecar["bounces"] = options.settings.bounces;
    sidecar["seed"] = options.settings.seed;
    sidecar["atlases"] = nlohmann::json::array();
    // the scene's own identity for the derived GUIDs: the name of the scene file (stable across
    // rebakes)
    const Guid sceneGuid = Guid::derive(Guid{0x4c4d4150u, 0x42414b45u}, sceneName, 0);
    std::vector<Guid> atlasGuids;
    for (size_t a = 0; a < result.atlases.size(); ++a) {
        const LightmapAtlasResult &atlas = result.atlases[a];
        const Guid guid = Guid::derive(sceneGuid, "lightmap", static_cast<uint32_t>(a));
        atlasGuids.push_back(guid);
        const fs::path source = folder / std::format("atlas_{}.hdr", a);
        if (!writeFile(source, encodeRadianceHdr(atlas.width, atlas.height, atlas.rgb), error)) {
            return false;
        }
        nlohmann::json meta;
        meta["guid"] = guid.toString();
        meta["importer"] = "texture";
        meta["metaVersion"] = 1;
        meta["settings"] = {{"kind", "hdr"}, {"mips", true}};
        if (!writeFile(fs::path(source.string() + ".meta"), meta.dump(2) + "\n", error)) {
            return false;
        }
        report->atlasFiles.push_back(source);
        nlohmann::json entry;
        entry["index"] = a;
        entry["guid"] = guid.toString();
        entry["source"] = forwardSlashes(fs::relative(source, options.projectRoot, ec));
        entry["width"] = atlas.width;
        entry["height"] = atlas.height;
        sidecar["atlases"].push_back(entry);
    }
    for (const Guid &guid : atlasGuids) {
        if (!runCooker(options, {"--only", guid.toString()}, "a lightmap atlas", error)) {
            return false;
        }
    }
    report->sidecar = options.scenePath;
    report->sidecar.replace_extension(".lightmaps.json");
    if (!writeFile(report->sidecar, sidecar.dump(2) + "\n", error)) {
        return false;
    }

    // --- the scene
    // ---------------------------------------------------------------------------------------------------------------------------
    for (const Collected &item : collected) {
        if (item.instance < 0) {
            continue;
        }
        const LightmapPlacement &placement = result.placements[static_cast<size_t>(item.instance)];
        MeshRenderer &renderer = reg.get<MeshRenderer>(item.entity);
        renderer.lightmap = placement.atlas;
        renderer.lightmapScaleOffset =
            glm::vec4(placement.scaleOffset[0], placement.scaleOffset[1], placement.scaleOffset[2],
                      placement.scaleOffset[3]);
        ++report->bakedRenderers;
    }
    return true;
}

} // namespace stok
