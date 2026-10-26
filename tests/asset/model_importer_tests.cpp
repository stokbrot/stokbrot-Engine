#include "importers/model_importer.hpp"
#include "stok/anim/clip.hpp"
#include "stok/anim/skeleton.hpp"
#include "stok/asset/model_asset.hpp"
#include "stok/runtime/model_animation.hpp"
#include "stok/core/vfs.hpp"

#include <doctest/doctest.h>
#include <glm/glm.hpp>
#include <glm/gtc/quaternion.hpp>
#include <nlohmann/json.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

// The model importer reads glTF through the Vfs, so every test mounts test_assets/ as project:// (read-only).

namespace {

namespace fs = std::filesystem;
using nlohmann::json;
using stok::ModelData;
using stok::ModelImportSettings;
using stok::ModelImportStats;

struct Assets {
    stok::Vfs vfs;
    Assets() {
        std::string error;
        REQUIRE_MESSAGE(vfs.mountFolder("project", fs::path(STOK_TEST_ASSETS_DIR), 0, false, &error), error);
    }
};

ModelData importOk(const Assets &assets, const std::string &path, const ModelImportSettings &settings = {},
                   ModelImportStats *stats = nullptr) {
    ModelData model;
    std::string error;
    REQUIRE_MESSAGE(stok::importModel(assets.vfs, path, settings, &model, stats, &error), path << ": " << error);
    return model;
}

json readJson(const std::string &relative) {
    std::ifstream in(fs::path(STOK_TEST_ASSETS_DIR) / relative, std::ios::binary);
    REQUIRE(in.good());
    return json::parse(in);
}

bool near(float a, float b, float tolerance = 1e-5f) {
    return std::fabs(a - b) <= tolerance;
}

glm::mat4 matrixOf(const stok::ModelInstance &instance) {
    glm::mat4 m;
    std::memcpy(&m[0][0], instance.world, sizeof(instance.world));
    return m;
}

bool sameMatrix(const glm::mat4 &a, const glm::mat4 &b) {
    for (int c = 0; c < 4; ++c) {
        for (int r = 0; r < 4; ++r) {
            if (!near(a[c][r], b[c][r])) {
                return false;
            }
        }
    }
    return true;
}

// What the glTF itself says about each triangle primitive, in file order: triangle count and POSITION min/max.
struct ExpectedPrimitive {
    int64_t triangles = 0;
    float min[3] = {};
    float max[3] = {};
};

std::vector<ExpectedPrimitive> expectedPrimitives(const json &gltf) {
    std::vector<ExpectedPrimitive> result;
    for (const json &mesh : gltf["meshes"]) {
        for (const json &primitive : mesh["primitives"]) {
            const json &position = gltf["accessors"][primitive["attributes"]["POSITION"].get<int>()];
            ExpectedPrimitive expected;
            const int64_t indices = primitive.contains("indices") ? gltf["accessors"][primitive["indices"].get<int>()]["count"].get<int64_t>()
                                                                  : position["count"].get<int64_t>();
            expected.triangles = indices / 3;
            for (int axis = 0; axis < 3; ++axis) {
                expected.min[axis] = position["min"][axis].get<float>();
                expected.max[axis] = position["max"][axis].get<float>();
            }
            result.push_back(expected);
        }
    }
    return result;
}

} // namespace

TEST_CASE("Model: a box imports with the triangle count and bounds the glTF declares") {
    Assets assets;
    ModelImportStats stats;
    const ModelData model = importOk(assets, "project://models/box.gltf", {}, &stats);
    const auto expected = expectedPrimitives(readJson("models/box.gltf"));

    REQUIRE(model.meshes.size() == 1);
    REQUIRE(model.submeshes.size() == expected.size());
    CHECK(model.instances.size() == 1);
    CHECK(model.triangleCount(0) == 12);
    CHECK(model.triangleCount(0) == expected[0].triangles);
    CHECK(model.vertices.size() == 24); // 4 per face: normals differ, so nothing welds
    CHECK(stats.sourceVertices == 24);
    CHECK(stats.generatedNormals == 0);
    CHECK(stats.missingTangents == 1);
    CHECK((model.submeshes[0].flags & stok::SUBMESH_HAS_TANGENTS) == 0);
    for (int axis = 0; axis < 3; ++axis) {
        CHECK(near(model.submeshes[0].bounds.min[axis], expected[0].min[axis], 1e-6f));
        CHECK(near(model.submeshes[0].bounds.max[axis], expected[0].max[axis], 1e-6f));
        CHECK(near(model.meshes[0].bounds.min[axis], expected[0].min[axis], 1e-6f));
        CHECK(near(model.meshes[0].bounds.max[axis], expected[0].max[axis], 1e-6f));
        CHECK(near(model.submeshes[0].bounds.sphereCenter[axis], 0.0f));
    }
    CHECK(near(model.submeshes[0].bounds.sphereRadius, std::sqrt(0.75f)));
    // unit-length normals, uvs inside the unit square
    for (const stok::ModelVertex &v : model.vertices) {
        CHECK(near(std::sqrt(v.normal[0] * v.normal[0] + v.normal[1] * v.normal[1] + v.normal[2] * v.normal[2]), 1.0f, 1e-4f));
        CHECK((v.uv[0] >= 0.0f && v.uv[0] <= 1.0f && v.uv[1] >= 0.0f && v.uv[1] <= 1.0f));
    }
}

TEST_CASE("Model: nodes are flattened into instances with world matrices") {
    Assets assets;
    ModelImportStats stats;
    const ModelData model = importOk(assets, "project://models/multi_node.gltf", {}, &stats);
    const auto expected = expectedPrimitives(readJson("models/multi_node.gltf"));

    REQUIRE(model.meshes.size() == 2);
    REQUIRE(model.submeshes.size() == 3);
    REQUIRE(expected.size() == 3);
    CHECK(model.meshes[0].submeshCount == 2);
    CHECK(model.meshes[1].submeshCount == 1);
    CHECK(model.submeshes[0].materialSlot == 0);
    CHECK(model.submeshes[1].materialSlot == 1);
    CHECK(model.submeshes[2].materialSlot == stok::MODEL_NO_MATERIAL);
    // triangle counts and bounds of every submesh equal what the accessors say (a non-indexed primitive included)
    for (size_t s = 0; s < model.submeshes.size(); ++s) {
        CHECK(model.lod(s, 0).indexCount / 3 == expected[s].triangles);
        for (int axis = 0; axis < 3; ++axis) {
            CHECK(near(model.submeshes[s].bounds.min[axis], expected[s].min[axis], 1e-6f));
            CHECK(near(model.submeshes[s].bounds.max[axis], expected[s].max[axis], 1e-6f));
        }
    }
    // the mesh bounds are the union of its submeshes
    CHECK(near(model.meshes[0].bounds.max[2], 0.5f));
    CHECK(near(model.meshes[0].bounds.min[2], 0.0f));
    // tangents only where the source had them; normals are generated where it had none
    CHECK((model.submeshes[0].flags & stok::SUBMESH_HAS_TANGENTS) != 0);
    CHECK((model.submeshes[1].flags & stok::SUBMESH_HAS_TANGENTS) == 0);
    CHECK(stats.generatedNormals == 1);
    CHECK(stats.missingTangents == 2);
    for (uint32_t i = 0; i < model.submeshes[1].vertexCount; ++i) {
        const stok::ModelVertex &v = model.vertices[model.submeshes[1].vertexOffset + i];
        CHECK(near(v.normal[0], 0.0f));
        CHECK(near(v.normal[1], 0.0f));
        CHECK(near(v.normal[2], 1.0f));
        CHECK(v.tangent[0] == 0.0f);
        CHECK(v.tangent[3] == 0.0f);
    }

    // instances in depth-first order: quad (child 1 of root), strip (child 2 of root), second quad (second root)
    REQUIRE(model.instances.size() == 3);
    const glm::mat4 root = glm::translate(glm::mat4(1.0f), glm::vec3(1, 2, 3))
                           * glm::mat4_cast(glm::angleAxis(glm::half_pi<float>(), glm::vec3(0, 1, 0)))
                           * glm::scale(glm::mat4(1.0f), glm::vec3(2.0f));
    CHECK(model.instances[0].meshIndex == 0);
    CHECK(model.instances[1].meshIndex == 1);
    CHECK(model.instances[2].meshIndex == 0);
    CHECK(sameMatrix(matrixOf(model.instances[0]), root * glm::translate(glm::mat4(1.0f), glm::vec3(0, 1, 0))));
    CHECK(sameMatrix(matrixOf(model.instances[1]), root * glm::translate(glm::mat4(1.0f), glm::vec3(5, 0, 0))));
    CHECK(sameMatrix(matrixOf(model.instances[2]), glm::translate(glm::mat4(1.0f), glm::vec3(-3, 0, 0))));
}

TEST_CASE("Model: the LOD chain shrinks strictly and lands near the requested ratios") {
    Assets assets;
    ModelImportStats stats;
    const ModelData model = importOk(assets, "project://models/grid.glb", {}, &stats); // defaults: 0.5 and 0.25
    REQUIRE(model.lodCount == 3);
    REQUIRE(model.submeshes.size() == 1);
    const int64_t full = model.triangleCount(0);
    const int64_t half = model.triangleCount(1);
    const int64_t quarter = model.triangleCount(2);
    INFO("triangles per level: " << full << " " << half << " " << quarter);
    CHECK(full == 2048); // 32 x 32 quads
    CHECK(half < full);
    CHECK(quarter < half);
    CHECK(half >= 1024 * 0.8);
    CHECK(half <= 1024 * 1.2);
    CHECK(quarter >= 512 * 0.8);
    CHECK(quarter <= 512 * 1.2);
    CHECK(model.lod(0, 0).error == 0.0f);
    CHECK(model.lod(0, 1).error >= 0.0f);
    CHECK(stats.generatedNormals == 1); // the grid has no normals
    CHECK(stats.trianglesPerLod[0] == full);
    CHECK(stats.trianglesPerLod[2] == quarter);
    // every level indexes into the submesh's own vertices
    for (uint32_t level = 0; level < model.lodCount; ++level) {
        const stok::ModelLod &lod = model.lod(0, level);
        for (uint32_t i = 0; i < lod.indexCount; ++i) {
            CHECK(model.indices[lod.firstIndex + i] < model.submeshes[0].vertexCount);
        }
    }
    // generated normals of this height field point up
    for (const stok::ModelVertex &v : model.vertices) {
        CHECK(v.normal[1] > 0.5f);
    }
}

TEST_CASE("Model: the lodRatios setting is parsed and validated") {
    ModelImportSettings settings;
    std::string error;
    CHECK(ModelImportSettings::parse("", &settings, &error));
    CHECK(settings.lodRatios == std::vector<float>{0.5f, 0.25f});
    CHECK(ModelImportSettings::parse("{}", &settings, &error));
    CHECK(settings.lodRatios == std::vector<float>{0.5f, 0.25f});
    CHECK(ModelImportSettings::parse(R"({"lodRatios":[0.1]})", &settings, &error));
    CHECK(settings.lodRatios == std::vector<float>{0.1f});
    CHECK(ModelImportSettings::parse(R"({"lodRatios":[]})", &settings, &error));
    CHECK(settings.lodRatios.empty());

    for (const char *bad : {R"({"lodRatios":[0.5,0.6]})", R"({"lodRatios":[0.5,0.5]})", R"({"lodRatios":[1.0]})",
                            R"({"lodRatios":[0]})", R"({"lodRatios":[-0.2]})", R"({"lodRatios":"half"})",
                            R"({"lodRatios":[0.9,0.8,0.7,0.6,0.5,0.4,0.3,0.2]})", R"({"lodratios":[0.5]})", R"([0.5])",
                            "not json"}) {
        error.clear();
        ModelImportSettings untouched;
        untouched.lodRatios = {0.7f};
        CHECK_MESSAGE(!ModelImportSettings::parse(bad, &untouched, &error), bad);
        CHECK_MESSAGE(!error.empty(), bad);
        CHECK(untouched.lodRatios == std::vector<float>{0.7f}); // a failed parse leaves the output alone
    }
}

TEST_CASE("Model: custom ratios change the number of levels") {
    Assets assets;
    ModelImportSettings none;
    none.lodRatios = {};
    CHECK(importOk(assets, "project://models/grid.glb", none).lodCount == 1);

    ModelImportSettings one;
    one.lodRatios = {0.1f};
    const ModelData model = importOk(assets, "project://models/grid.glb", one);
    REQUIRE(model.lodCount == 2);
    CHECK(model.triangleCount(1) < model.triangleCount(0) / 5);
}

TEST_CASE("Model: importing twice gives byte-identical payloads") {
    Assets assets;
    for (const char *path : {"project://models/box.gltf", "project://models/multi_node.gltf", "project://models/grid.glb"}) {
        const std::vector<uint8_t> a = stok::writeModelPayload(importOk(assets, path));
        const std::vector<uint8_t> b = stok::writeModelPayload(importOk(assets, path));
        CHECK_MESSAGE(a == b, path);
        CHECK(a.size() % 16 == 0);
    }
}

TEST_CASE("Model: the payload round-trips") {
    Assets assets;
    const ModelData model = importOk(assets, "project://models/multi_node.gltf");
    const std::vector<uint8_t> payload = stok::writeModelPayload(model);
    std::string error;
    const auto back = stok::readModelPayload(payload, &error);
    REQUIRE_MESSAGE(back.has_value(), error);
    CHECK(back->lodCount == model.lodCount);
    CHECK(back->vertices.size() == model.vertices.size());
    CHECK(back->indices == model.indices);
    CHECK(back->meshes.size() == model.meshes.size());
    CHECK(back->submeshes.size() == model.submeshes.size());
    CHECK(back->lods.size() == model.lods.size());
    CHECK(back->instances.size() == model.instances.size());
    CHECK(std::memcmp(back->vertices.data(), model.vertices.data(), model.vertices.size() * sizeof(stok::ModelVertex)) == 0);
    CHECK(stok::writeModelPayload(*back) == payload); // reading then writing changes nothing
}

TEST_CASE("Model: damaged payloads are rejected with a message") {
    Assets assets;
    const std::vector<uint8_t> good = stok::writeModelPayload(importOk(assets, "project://models/box.gltf"));
    const auto rejection = [](const std::vector<uint8_t> &bytes) {
        std::string error;
        const auto model = stok::readModelPayload(bytes, &error);
        return model ? std::string() : (error.empty() ? "<rejected without a message>" : error);
    };
    REQUIRE(rejection(good).empty());

    // every shorter length and one extra byte
    for (size_t length = 0; length < good.size(); ++length) {
        const std::vector<uint8_t> cut(good.begin(), good.begin() + static_cast<std::ptrdiff_t>(length));
        CHECK_MESSAGE(!rejection(cut).empty(), "length " << length);
    }
    std::vector<uint8_t> longer = good;
    longer.push_back(0);
    CHECK_FALSE(rejection(longer).empty());

    auto patched = [&good](size_t offset, uint32_t value) {
        std::vector<uint8_t> bytes = good;
        std::memcpy(bytes.data() + offset, &value, sizeof(value));
        return bytes;
    };
    CHECK_FALSE(rejection(patched(16, 0)).empty());                    // lodCount 0
    CHECK_FALSE(rejection(patched(16, stok::MODEL_MAX_LODS + 1)).empty());
    CHECK_FALSE(rejection(patched(0, 0xFFFFFFFFu)).empty());           // absurd vertex count
    CHECK_FALSE(rejection(patched(4, 0xFFFFFFFFu)).empty());           // absurd index count
    CHECK_FALSE(rejection(patched(32, 1)).empty());                    // reserved header bytes
    CHECK_FALSE(rejection(patched(20, 0xFFFFFFFFu)).empty());          // absurd instance count

    // an index past the submesh's vertices: the index section starts after the 64-byte header and 24 vertices
    const size_t indexSection = 64 + ((24 * sizeof(stok::ModelVertex) + 15) & ~size_t(15));
    CHECK_FALSE(rejection(patched(indexSection, 24)).empty());
    CHECK_FALSE(rejection(patched(indexSection, 0xFFFFFFFFu)).empty());
}

TEST_CASE("Model: bad sources fail with a message instead of crashing") {
    Assets assets;
    ModelData model;
    std::string error;
    CHECK_FALSE(stok::importModel(assets.vfs, "project://models/missing.gltf", {}, &model, nullptr, &error));
    CHECK_FALSE(error.empty());

    const fs::path dir = fs::temp_directory_path() / "stok_tests" / "asset" / "model_import";
    std::error_code ec;
    fs::remove_all(dir, ec);
    fs::create_directories(dir);
    stok::Vfs vfs;
    REQUIRE(vfs.mountFolder("project", dir, 0, false, &error));
    const auto expectFailure = [&](const std::string &name, const std::string &content, const std::string &mention) {
        std::ofstream(dir / name, std::ios::binary) << content;
        error.clear();
        CHECK_MESSAGE(!stok::importModel(vfs, "project://" + name, {}, &model, nullptr, &error), name);
        CHECK_MESSAGE(error.find(mention) != std::string::npos, name << ": '" << error << "' should mention '" << mention << "'");
    };
    expectFailure("garbage.gltf", "this is not json", "glTF");
    expectFailure("empty.gltf", R"({"asset":{"version":"2.0"}})", "no triangle geometry");
    // an external buffer that does not exist
    expectFailure("nobuffer.gltf",
                  R"({"asset":{"version":"2.0"},"scenes":[{"nodes":[0]}],"nodes":[{"mesh":0}],
                      "meshes":[{"primitives":[{"attributes":{"POSITION":0}}]}],
                      "accessors":[{"bufferView":0,"componentType":5126,"count":3,"type":"VEC3"}],
                      "bufferViews":[{"buffer":0,"byteLength":36}],"buffers":[{"uri":"gone.bin","byteLength":36}]})",
                  "buffer 0");
    // a buffer that is shorter than the glTF says
    std::ofstream(dir / "short.bin", std::ios::binary) << "12345678";
    expectFailure("shortbuffer.gltf",
                  R"({"asset":{"version":"2.0"},"scenes":[{"nodes":[0]}],"nodes":[{"mesh":0}],
                      "meshes":[{"primitives":[{"attributes":{"POSITION":0}}]}],
                      "accessors":[{"bufferView":0,"componentType":5126,"count":3,"type":"VEC3"}],
                      "bufferViews":[{"buffer":0,"byteLength":36}],"buffers":[{"uri":"short.bin","byteLength":36}]})",
                  "needs");
    // a node cycle must not hang the importer
    std::ofstream(dir / "tri.bin", std::ios::binary) << std::string(36, '\0');
    expectFailure("cycle.gltf",
                  R"({"asset":{"version":"2.0"},"scenes":[{"nodes":[0]}],
                      "nodes":[{"mesh":0,"children":[1]},{"children":[0]}],
                      "meshes":[{"primitives":[{"attributes":{"POSITION":0}}]}],
                      "accessors":[{"bufferView":0,"componentType":5126,"count":3,"type":"VEC3"}],
                      "bufferViews":[{"buffer":0,"byteLength":36}],"buffers":[{"uri":"tri.bin","byteLength":36}]})",
                  "twice");
    fs::remove_all(dir, ec);
}

// ---- Task 7.8b: skins and animations (test_assets/models/skinned_arm.glb) ------------------------------------------------------------

namespace {

// What skinning does on the GPU, on the CPU: sum of weight * skinMatrix * position.
glm::vec3 skinnedPosition(const ModelData &model, size_t vertex, const std::vector<glm::mat4> &palette) {
    const stok::ModelVertex &v = model.vertices[vertex];
    const stok::ModelSkinVertex &s = model.skin[vertex];
    glm::vec4 out(0.0f);
    for (int k = 0; k < 4; ++k) {
        out += s.weights[k] * (palette[s.joints[k]] * glm::vec4(v.position[0], v.position[1], v.position[2], 1.0f));
    }
    return glm::vec3(out);
}

size_t vertexAt(const ModelData &model, float x, float y) {
    for (size_t i = 0; i < model.vertices.size(); ++i) {
        if (near(model.vertices[i].position[0], x) && near(model.vertices[i].position[1], y)) {
            return i;
        }
    }
    FAIL("no vertex at " << x << ", " << y);
    return 0;
}

bool nearVec(const glm::vec3 &a, const glm::vec3 &b, float tolerance = 1e-4f) {
    return glm::length(a - b) <= tolerance;
}

} // namespace

TEST_CASE("Skin: the skeleton is ordered parent first with the pose of the nodes") {
    Assets assets;
    const ModelData model = importOk(assets, "project://models/skinned_arm.glb");
    REQUIRE(model.joints.size() == 2);
    // the glTF lists [tip, base]; the cooked order has the parent first
    CHECK(model.joints[0].name == "base");
    CHECK(model.joints[0].parent == -1);
    CHECK(model.joints[1].name == "tip");
    CHECK(model.joints[1].parent == 0);
    CHECK(near(model.joints[1].translation[1], 1.0f));
    CHECK(near(model.joints[0].translation[0], 0.0f));
    CHECK(near(model.joints[1].rotation[3], 1.0f));
    CHECK(model.skinned());
    // a skinned mesh node is placed by its joints: the node's own translation (5, 0, 0) is dropped
    REQUIRE(model.instances.size() == 1);
    CHECK(sameMatrix(matrixOf(model.instances[0]), glm::mat4(1.0f)));

    std::string error;
    const auto skeleton = stok::makeSkeleton(model, &error);
    REQUIRE_MESSAGE(skeleton, error);
    CHECK(skeleton->jointCount() == 2);
    CHECK(skeleton->jointIndex("tip").value_or(99) == 1);
}

TEST_CASE("Skin: weights and joint indices follow the reordered skeleton") {
    Assets assets;
    const ModelData model = importOk(assets, "project://models/skinned_arm.glb");
    REQUIRE(model.skin.size() == model.vertices.size());
    for (const stok::ModelSkinVertex &s : model.skin) {
        CHECK(near(s.weights[0] + s.weights[1] + s.weights[2] + s.weights[3], 1.0f));
    }
    // bottom vertices follow the base (joint 0), top vertices the tip (joint 1), the middle ones both half and half
    const stok::ModelSkinVertex &bottom = model.skin[vertexAt(model, 0.25f, 0.0f)];
    CHECK(bottom.joints[0] == 0);
    CHECK(near(bottom.weights[0], 1.0f));
    const stok::ModelSkinVertex &top = model.skin[vertexAt(model, 0.25f, 2.0f)];
    CHECK(top.joints[0] == 1);
    CHECK(near(top.weights[0], 1.0f));
    const stok::ModelSkinVertex &middle = model.skin[vertexAt(model, 0.25f, 1.0f)];
    CHECK(near(middle.weights[0], 0.5f));
    CHECK(near(middle.weights[1], 0.5f));
    CHECK(((middle.joints[0] == 0 && middle.joints[1] == 1) || (middle.joints[0] == 1 && middle.joints[1] == 0)));
}

TEST_CASE("Skin: the clip has the joint tracks and ignores channels outside the skin") {
    Assets assets;
    const ModelData model = importOk(assets, "project://models/skinned_arm.glb");
    REQUIRE(model.clips.size() == 1);
    const stok::ModelClip &clip = model.clips[0];
    CHECK(clip.name == "bend");
    CHECK(near(clip.duration, 1.0f));
    REQUIRE(clip.tracks.size() == 2); // the channel on the mesh node is dropped
    for (const stok::ModelClipTrack &track : clip.tracks) {
        if (track.joint == 1) { // tip: rotation only
            REQUIRE(track.rotationTimes.size() == 2);
            CHECK(near(track.rotations[4 + 2], std::sqrt(0.5f)));
            CHECK(track.translationTimes.empty());
        } else { // base: translation only
            REQUIRE(track.joint == 0);
            REQUIRE(track.translationTimes.size() == 2);
            CHECK(near(track.translations[3], 1.0f));
            CHECK(track.rotationTimes.empty());
        }
    }
}

TEST_CASE("Skin: joint matrices of the sampled clip move the vertices to the known positions") {
    Assets assets;
    const ModelData model = importOk(assets, "project://models/skinned_arm.glb");
    std::string error;
    const auto skeleton = stok::makeSkeleton(model, &error);
    REQUIRE_MESSAGE(skeleton, error);
    std::vector<std::shared_ptr<const stok::AnimationClip>> clips;
    REQUIRE_MESSAGE(stok::makeClips(model, *skeleton, &clips, &error), error);
    REQUIRE(clips.size() == 1);

    std::vector<stok::JointTransform> pose(skeleton->jointCount());
    std::vector<glm::mat4> palette(skeleton->jointCount());
    const auto poseAt = [&](float time) {
        REQUIRE(clips[0]->sample(*skeleton, time, pose));
        REQUIRE(skeleton->skinMatrices(pose, palette));
    };

    // t = 0 is the bind pose: nothing moves
    poseAt(0.0f);
    for (size_t i = 0; i < model.vertices.size(); ++i) {
        const stok::ModelVertex &v = model.vertices[i];
        CHECK(nearVec(skinnedPosition(model, i, palette), glm::vec3(v.position[0], v.position[1], v.position[2])));
    }
    // t = 1: the base moved +1 in x, the tip turned 90 degrees about Z around its own origin (1, 1, 0)
    poseAt(1.0f);
    CHECK(nearVec(skinnedPosition(model, vertexAt(model, 0.25f, 0.0f), palette), glm::vec3(1.25f, 0.0f, 0.0f)));
    CHECK(nearVec(skinnedPosition(model, vertexAt(model, 0.25f, 2.0f), palette), glm::vec3(0.0f, 1.25f, 0.0f)));
    CHECK(nearVec(skinnedPosition(model, vertexAt(model, -0.25f, 2.0f), palette), glm::vec3(0.0f, 0.75f, 0.0f)));
    CHECK(nearVec(skinnedPosition(model, vertexAt(model, 0.25f, 1.0f), palette), glm::vec3(1.125f, 1.125f, 0.0f)));
    // halfway: the base is at +0.5, the tip turned 45 degrees; the top vertex is (0.25, 1) from the tip origin (0.5, 1)
    poseAt(0.5f);
    const float c = std::sqrt(0.5f);
    CHECK(nearVec(skinnedPosition(model, vertexAt(model, 0.25f, 2.0f), palette),
                  glm::vec3(0.5f + 0.25f * c - 1.0f * c, 1.0f + 0.25f * c + 1.0f * c, 0.0f)));
}

TEST_CASE("Skin: the payload with a skin round-trips and damaged skin sections are rejected") {
    Assets assets;
    const ModelData model = importOk(assets, "project://models/skinned_arm.glb");
    const std::vector<uint8_t> payload = stok::writeModelPayload(model);
    std::string error;
    const auto back = stok::readModelPayload(payload, &error);
    REQUIRE_MESSAGE(back.has_value(), error);
    CHECK(back->joints.size() == model.joints.size());
    CHECK(back->joints[1].name == "tip");
    CHECK(back->skin.size() == model.skin.size());
    CHECK(std::memcmp(back->skin.data(), model.skin.data(), model.skin.size() * sizeof(stok::ModelSkinVertex)) == 0);
    REQUIRE(back->clips.size() == 1);
    CHECK(back->clips[0].name == "bend");
    CHECK(back->clips[0].tracks.size() == 2);
    CHECK(stok::writeModelPayload(*back) == payload);

    const auto rejection = [](const std::vector<uint8_t> &bytes) {
        std::string message;
        const auto read = stok::readModelPayload(bytes, &message);
        return read ? std::string() : (message.empty() ? "<rejected without a message>" : message);
    };
    for (size_t length = 0; length < payload.size(); ++length) {
        const std::vector<uint8_t> cut(payload.begin(), payload.begin() + static_cast<std::ptrdiff_t>(length));
        CHECK_MESSAGE(!rejection(cut).empty(), "length " << length);
    }
    // a skin entry that points at a joint the skeleton does not have: find the first skin vertex's bytes in the payload
    std::vector<uint8_t> bad = payload;
    const auto *skinBytes = reinterpret_cast<const uint8_t *>(model.skin.data());
    const auto where = std::search(bad.begin(), bad.end(), skinBytes, skinBytes + sizeof(stok::ModelSkinVertex));
    REQUIRE(where != bad.end());
    const uint16_t outside = 7;
    std::memcpy(&*where, &outside, sizeof(outside));
    CHECK(rejection(bad).find("joint") != std::string::npos);

    // a model without a skin has no skin data
    const ModelData box = importOk(assets, "project://models/box.gltf");
    CHECK_FALSE(box.skinned());
    CHECK(box.skin.empty());
    CHECK(box.clips.empty());
}

// ---- Lightmap UVs (Task 11.9a, decision 103) ----

namespace {

// Charts of the LOD 0 triangles: two triangles are in one chart when they share a (split) vertex, because the cooker splits a vertex wherever
// two charts meet, so a shared vertex index always means one chart.
struct LightmapTriangles {
    std::vector<std::array<uint32_t, 3>> corners; // absolute vertex indices
    std::vector<uint32_t> chart;
};

LightmapTriangles lightmapTriangles(const ModelData &model) {
    LightmapTriangles result;
    for (size_t s = 0; s < model.submeshes.size(); ++s) {
        const stok::ModelLod &lod = model.lod(s, 0);
        for (uint32_t i = 0; i < lod.indexCount; i += 3) {
            const uint32_t base = model.submeshes[s].vertexOffset;
            result.corners.push_back({base + model.indices[lod.firstIndex + i], base + model.indices[lod.firstIndex + i + 1],
                                      base + model.indices[lod.firstIndex + i + 2]});
        }
    }
    std::vector<uint32_t> parent(result.corners.size());
    for (uint32_t i = 0; i < parent.size(); ++i) {
        parent[i] = i;
    }
    const auto find = [&parent](uint32_t x) {
        while (parent[x] != x) {
            parent[x] = parent[parent[x]];
            x = parent[x];
        }
        return x;
    };
    std::vector<int64_t> owner(model.vertices.size(), -1);
    for (uint32_t t = 0; t < result.corners.size(); ++t) {
        for (const uint32_t v : result.corners[t]) {
            if (owner[v] < 0) {
                owner[v] = t;
            } else {
                parent[find(t)] = find(static_cast<uint32_t>(owner[v]));
            }
        }
    }
    for (uint32_t t = 0; t < parent.size(); ++t) {
        result.chart.push_back(find(t));
    }
    return result;
}

// Rasterises every LOD 0 triangle into the atlas (texel centres) and counts texels covered by triangles of two different charts.
int overlappingTexels(const ModelData &model, int *coveredTexels) {
    const LightmapTriangles tris = lightmapTriangles(model);
    const int width = static_cast<int>(model.lightmapWidth), height = static_cast<int>(model.lightmapHeight);
    std::vector<int64_t> texelChart(size_t(width) * size_t(height), -1);
    int overlaps = 0;
    *coveredTexels = 0;
    for (size_t t = 0; t < tris.corners.size(); ++t) {
        glm::vec2 p[3];
        for (int k = 0; k < 3; ++k) {
            const stok::ModelLightmapUv &uv = model.lightmapUvs[tris.corners[t][k]];
            p[k] = glm::vec2(uv.uv[0] * float(width), uv.uv[1] * float(height));
        }
        const float area = (p[1].x - p[0].x) * (p[2].y - p[0].y) - (p[2].x - p[0].x) * (p[1].y - p[0].y);
        if (std::fabs(area) < 1e-9f) {
            continue;
        }
        const int x0 = std::max(0, static_cast<int>(std::floor(std::min({p[0].x, p[1].x, p[2].x}))));
        const int x1 = std::min(width - 1, static_cast<int>(std::ceil(std::max({p[0].x, p[1].x, p[2].x}))));
        const int y0 = std::max(0, static_cast<int>(std::floor(std::min({p[0].y, p[1].y, p[2].y}))));
        const int y1 = std::min(height - 1, static_cast<int>(std::ceil(std::max({p[0].y, p[1].y, p[2].y}))));
        for (int y = y0; y <= y1; ++y) {
            for (int x = x0; x <= x1; ++x) {
                const glm::vec2 c(float(x) + 0.5f, float(y) + 0.5f);
                const float w0 = ((p[1].x - c.x) * (p[2].y - c.y) - (p[2].x - c.x) * (p[1].y - c.y)) / area;
                const float w1 = ((p[2].x - c.x) * (p[0].y - c.y) - (p[0].x - c.x) * (p[2].y - c.y)) / area;
                const float w2 = 1.0f - w0 - w1;
                if (w0 < 0.0f || w1 < 0.0f || w2 < 0.0f) {
                    continue;
                }
                int64_t &cell = texelChart[size_t(y) * size_t(width) + size_t(x)];
                if (cell < 0) {
                    cell = tris.chart[t];
                    ++*coveredTexels;
                } else if (cell != tris.chart[t]) {
                    ++overlaps;
                }
            }
        }
    }
    return overlaps;
}

} // namespace

TEST_CASE("Lightmap UVs: a static model gets a second UV set inside 0..1 and charts do not overlap") {
    Assets assets;
    for (const char *path : {"project://models/box.gltf", "project://models/multi_node.gltf", "project://models/grid.glb"}) {
        ModelImportStats stats;
        const ModelData model = importOk(assets, path, {}, &stats);
        CAPTURE(path);
        REQUIRE(model.hasLightmapUvs());
        REQUIRE(model.lightmapUvs.size() == model.vertices.size());
        CHECK(model.lightmapWidth > 0);
        CHECK(model.lightmapHeight > 0);
        CHECK(model.lightmapPadding == 2);
        CHECK(stats.lightmapCharts > 0);
        CHECK(stats.lightmapWidth == model.lightmapWidth);
        for (const stok::ModelLightmapUv &uv : model.lightmapUvs) {
            CHECK((uv.uv[0] >= 0.0f && uv.uv[0] <= 1.0f && uv.uv[1] >= 0.0f && uv.uv[1] <= 1.0f));
        }
        int covered = 0;
        CHECK(overlappingTexels(model, &covered) == 0);
        CHECK(covered > 0);
    }
}

TEST_CASE("Lightmap UVs: the first UV set, positions and triangle counts are unchanged by the unwrap") {
    Assets assets;
    ModelImportSettings off;
    off.lightmapTexelsPerMeter = 0.0f;
    for (const char *path : {"project://models/box.gltf", "project://models/grid.glb"}) {
        const ModelData without = importOk(assets, path, off);
        const ModelData with = importOk(assets, path);
        CAPTURE(path);
        CHECK_FALSE(without.hasLightmapUvs());
        CHECK(without.lightmapWidth == 0);
        REQUIRE(with.lodCount == without.lodCount);
        for (uint32_t level = 0; level < with.lodCount; ++level) {
            CHECK(with.triangleCount(level) == without.triangleCount(level));
        }
        CHECK(with.vertices.size() >= without.vertices.size()); // the split only adds copies
        // LOD 0 keeps the triangles in order and with the same vertex data
        for (size_t s = 0; s < with.submeshes.size(); ++s) {
            const stok::ModelLod &a = with.lod(s, 0), &b = without.lod(s, 0);
            REQUIRE(a.indexCount == b.indexCount);
            for (uint32_t i = 0; i < a.indexCount; ++i) {
                const stok::ModelVertex &va = with.vertices[with.submeshes[s].vertexOffset + with.indices[a.firstIndex + i]];
                const stok::ModelVertex &vb = without.vertices[without.submeshes[s].vertexOffset + without.indices[b.firstIndex + i]];
                CHECK(std::memcmp(&va, &vb, sizeof(va)) == 0);
            }
        }
    }
}

TEST_CASE("Lightmap UVs: skinned models get none") {
    Assets assets;
    const ModelData model = importOk(assets, "project://models/skinned_arm.glb");
    CHECK(model.skinned());
    CHECK_FALSE(model.hasLightmapUvs());
    CHECK(model.lightmapWidth == 0);
}

TEST_CASE("Lightmap UVs: the payload round-trips and is deterministic") {
    Assets assets;
    for (const char *path : {"project://models/box.gltf", "project://models/grid.glb"}) {
        const ModelData model = importOk(assets, path);
        REQUIRE(model.hasLightmapUvs());
        const std::vector<uint8_t> payload = stok::writeModelPayload(model);
        CHECK(payload == stok::writeModelPayload(importOk(assets, path)));
        std::string error;
        const auto back = stok::readModelPayload(payload, &error);
        REQUIRE_MESSAGE(back.has_value(), error);
        CHECK(back->lightmapWidth == model.lightmapWidth);
        CHECK(back->lightmapHeight == model.lightmapHeight);
        CHECK(back->lightmapPadding == model.lightmapPadding);
        REQUIRE(back->lightmapUvs.size() == model.lightmapUvs.size());
        CHECK(std::memcmp(back->lightmapUvs.data(), model.lightmapUvs.data(), model.lightmapUvs.size() * sizeof(stok::ModelLightmapUv)) == 0);
        CHECK(stok::writeModelPayload(*back) == payload);

        // damaged lightmap sections
        const auto rejection = [](const std::vector<uint8_t> &bytes) {
            std::string message;
            const auto read = stok::readModelPayload(bytes, &message);
            return read ? std::string() : (message.empty() ? "<rejected without a message>" : message);
        };
        const auto patched = [&payload](size_t offset, uint32_t value) {
            std::vector<uint8_t> bytes = payload;
            std::memcpy(bytes.data() + offset, &value, sizeof(value));
            return bytes;
        };
        CHECK_FALSE(rejection(patched(32, 1)).empty()); // count is neither 0 nor the vertex count
        CHECK_FALSE(rejection(patched(36, 0)).empty()); // no atlas width
        CHECK_FALSE(rejection(patched(40, 0)).empty()); // no atlas height
        CHECK_FALSE(rejection(patched(48, 1)).empty()); // reserved bytes
        std::vector<uint8_t> outside = payload;         // a UV outside 0..1
        const auto *uvBytes = reinterpret_cast<const uint8_t *>(model.lightmapUvs.data());
        const auto where = std::search(outside.begin(), outside.end(), uvBytes, uvBytes + sizeof(stok::ModelLightmapUv));
        REQUIRE(where != outside.end());
        const float two = 2.0f;
        std::memcpy(&*where, &two, sizeof(two));
        CHECK(rejection(outside).find("lightmap UV") != std::string::npos);
    }
}

TEST_CASE("Lightmap UVs: the settings are parsed and validated") {
    ModelImportSettings settings;
    std::string error;
    CHECK(settings.lightmapTexelsPerMeter == 8.0f);
    CHECK(settings.lightmapPadding == 2);
    CHECK(ModelImportSettings::parse(R"({"lightmapTexelsPerMeter":16,"lightmapPadding":4})", &settings, &error));
    CHECK(settings.lightmapTexelsPerMeter == 16.0f);
    CHECK(settings.lightmapPadding == 4);
    CHECK(ModelImportSettings::parse(R"({"lightmapTexelsPerMeter":0})", &settings, &error)); // 0 = no lightmap UVs
    CHECK(settings.lightmapTexelsPerMeter == 0.0f);
    for (const char *bad : {R"({"lightmapTexelsPerMeter":-1})", R"({"lightmapTexelsPerMeter":100000})", R"({"lightmapTexelsPerMeter":"8"})",
                            R"({"lightmapPadding":-1})", R"({"lightmapPadding":1000})", R"({"lightmapPadding":1.5})"}) {
        error.clear();
        ModelImportSettings untouched;
        CHECK_MESSAGE(!ModelImportSettings::parse(bad, &untouched, &error), bad);
        CHECK_MESSAGE(!error.empty(), bad);
        CHECK(untouched.lightmapTexelsPerMeter == 8.0f);
        CHECK(untouched.lightmapPadding == 2);
    }

    // the padding setting reaches the cooked model, and a denser setting makes a bigger atlas
    Assets assets;
    ModelImportSettings coarse, dense;
    coarse.lightmapTexelsPerMeter = 4.0f;
    dense.lightmapTexelsPerMeter = 32.0f;
    dense.lightmapPadding = 3;
    const ModelData a = importOk(assets, "project://models/grid.glb", coarse);
    const ModelData b = importOk(assets, "project://models/grid.glb", dense);
    CHECK(b.lightmapPadding == 3);
    CHECK(uint64_t(b.lightmapWidth) * b.lightmapHeight > uint64_t(a.lightmapWidth) * a.lightmapHeight);
}
