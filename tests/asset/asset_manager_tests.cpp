// The runtime asset manager (Task 3.6a) on the real GPU: typed handles, reference counting, fallbacks, dependencies and unloading.
// The cooked assets are made here from test_assets/models/cutout.glb (a mask material with a texture, and a plain one).
#include "importers/model_importer.hpp"
#include "importers/texture_importer.hpp"
#include "stok/asset/asset_manager.hpp"
#include "stok/asset/cooked_asset.hpp"
#include "stok/asset/material_asset.hpp"
#include "stok/asset/model_asset.hpp"
#include "stok/asset/texture_asset.hpp"
#include "stok/core/frame_stats.hpp"
#include "stok/core/jobs.hpp"
#include "stok/core/vfs.hpp"
#include "stok/gpu/gpu_device.hpp"
#include "stok/render/renderer.hpp"

#include <doctest/doctest.h>

#include <algorithm>
#include <atomic>
#include <filesystem>
#include <memory>
#include <random>
#include <string>
#include <thread>
#include <vector>

namespace {

using namespace stok;
namespace fs = std::filesystem;

struct CleanRun {
    GpuValidationCounts validation = gpuValidationCounts();
    int64_t leaks = gpuLeakedResources();
    ~CleanRun() {
        const GpuValidationCounts now = gpuValidationCounts();
        CHECK_MESSAGE(now.errors == validation.errors, "validation errors during the test");
        CHECK_MESSAGE(now.warnings == validation.warnings, "validation warnings during the test");
        CHECK(gpuLeakedResources() == leaks);
    }
};

const Guid MODEL_GUID{0x1111222233334444ull, 0x5555666677778888ull};

struct World {
    fs::path cache;
    Vfs vfs;
    std::unique_ptr<GpuDevice> device;
    std::unique_ptr<Renderer> renderer;

    World() {
        static std::atomic<int> counter{0};
        cache = fs::temp_directory_path() / ("stok_asset_manager_test_" + std::to_string(counter++) + "_" +
                                             std::to_string(fs::file_time_type::clock::now().time_since_epoch().count()));
        fs::create_directories(cache);
        std::string error;
        REQUIRE_MESSAGE(vfs.mountFolder("engine", STOK_TEST_ENGINE_ASSETS, 0, false, &error), error);
        REQUIRE_MESSAGE(vfs.mountFolder("project", fs::path(STOK_TEST_ASSETS_DIR), 0, false, &error), error);
        REQUIRE_MESSAGE(vfs.mountFolder("cache", cache, 0, true, &error), error);
        device = GpuDevice::create({}, &error);
        REQUIRE_MESSAGE(device != nullptr, error);
        renderer = Renderer::create(*device, {.width = 64, .height = 48, .vfs = &vfs}, &error);
        REQUIRE_MESSAGE(renderer != nullptr, error);
    }
    ~World() {
        renderer.reset();
        device.reset();
        std::error_code ignored;
        fs::remove_all(cache, ignored);
    }

    void write(AssetType type, Guid guid, const std::vector<uint8_t> &payload) {
        CookedHeader header;
        header.type = type;
        header.typeVersion = cookedTypeVersion(type);
        header.importerVersion = cookedImporterVersion(type);
        header.guid = guid;
        std::string error;
        REQUIRE_MESSAGE(writeCookedFile(vfs, header, payload, &error), error);
    }

    // What `stok_cooker cook` does for cutout.glb under MODEL_GUID.
    void cookCutout() {
        std::string error;
        ModelData model;
        ModelMaterials materials;
        REQUIRE_MESSAGE(importModel(vfs, "project://models/cutout.glb", {}, &model, nullptr, &error, &materials, MODEL_GUID), error);
        for (const ModelImageJob &job : materials.images) {
            TextureImportSettings settings;
            settings.kind = job.kind;
            TextureAssetInfo info;
            std::vector<uint8_t> chain;
            REQUIRE_MESSAGE(importTextureBytes(job.bytes, job.name, settings, false, &info, &chain, nullptr, &error), error);
            write(AssetType::Texture, job.guid, writeTexturePayload(info, chain));
        }
        for (size_t i = 0; i < materials.materials.size(); ++i) {
            write(AssetType::Material, modelMaterialGuid(MODEL_GUID, static_cast<uint32_t>(i)), writeMaterialPayload(materials.materials[i]));
        }
        write(AssetType::Model, MODEL_GUID, writeModelPayload(model));
    }
};

Guid ringTextureGuid() {
    return modelImageGuid(MODEL_GUID, "color", 0);
}

} // namespace

TEST_CASE("AssetManager: an unknown GUID is Failed with a fallback, and asking again does not load again") {
    CleanRun clean;
    World world;
    AssetManager assets(*world.renderer, world.vfs);
    const Guid unknown = *Guid::parse("00112233445566778899aabbccddeeff");

    TextureRef texture = assets.loadTexture(unknown);
    REQUIRE(texture.valid());
    CHECK(texture.state() == AssetState::Failed);
    CHECK_FALSE(texture.error().empty());
    CHECK(texture.error().find(unknown.toString()) != std::string::npos);
    CHECK_FALSE(texture.gpu().isNull()); // the checker
    CHECK(texture.guid() == unknown);

    TextureRef again = assets.loadTexture(unknown);
    CHECK(again.useCount() == 2);
    AssetManagerStats stats = assets.stats();
    CHECK(stats.textures.failedTotal == 1); // one attempt, so one warning
    CHECK(stats.textures.perState[static_cast<size_t>(AssetState::Failed)] == 1);
    CHECK(stats.cacheHits == 1);

    MaterialRef material = assets.loadMaterial(unknown);
    CHECK(material.state() == AssetState::Failed);
    CHECK(material.data() == MaterialData{}); // the default material
    ModelRef model = assets.loadModel(unknown);
    CHECK(model.state() == AssetState::Failed);
    REQUIRE(model.draws().size() == 1); // the grey cube
    CHECK_FALSE(model.draws()[0].mesh.isNull());

    // the same GUID as another type is another asset, and a model file is no texture
    world.cookCutout();
    TextureRef notATexture = assets.loadTexture(MODEL_GUID);
    CHECK(notATexture.state() == AssetState::Failed);

    // dropping the last handle forgets the failure: the next ask tries again
    texture.reset();
    again.reset();
    CHECK(assets.stats().textures.perState[static_cast<size_t>(AssetState::Failed)] == 1); // only notATexture is left
    TextureRef third = assets.loadTexture(unknown);
    CHECK(assets.stats().textures.failedTotal == 3); // unknown, MODEL_GUID, unknown again
}

TEST_CASE("AssetManager: a model loads with its materials and textures and unloads with its last handle") {
    CleanRun clean;
    World world;
    world.cookCutout();
    {
        AssetManager assets(*world.renderer, world.vfs);
        ModelRef model = assets.loadModel(MODEL_GUID);
        REQUIRE(model.state() == AssetState::Ready);
        CHECK(model.error().empty());

        const std::vector<MeshDraw> &draws = model.draws();
        REQUIRE(draws.size() == 2);
        // the ring: alpha mask, double sided, textured; the backdrop: opaque, blue, no texture
        const MaterialDesc *ring = world.renderer->materialDesc(draws[0].material);
        const MaterialDesc *backdrop = world.renderer->materialDesc(draws[1].material);
        REQUIRE(ring != nullptr);
        REQUIRE(backdrop != nullptr);
        CHECK(ring->alphaMode == MaterialAlphaMode::Mask);
        CHECK(ring->alphaCutoff == doctest::Approx(0.5f));
        CHECK(ring->doubleSided);
        CHECK_FALSE(ring->textures[0].isNull());
        CHECK(backdrop->alphaMode == MaterialAlphaMode::Opaque);
        CHECK_FALSE(backdrop->doubleSided);
        CHECK(backdrop->textures[0].isNull());
        CHECK(backdrop->baseColor[2] == doctest::Approx(0.8f));

        AssetManagerStats stats = assets.stats();
        CHECK(stats.models.perState[static_cast<size_t>(AssetState::Ready)] == 1);
        CHECK(stats.materials.perState[static_cast<size_t>(AssetState::Ready)] == 2);
        CHECK(stats.textures.perState[static_cast<size_t>(AssetState::Ready)] == 1);
        CHECK(stats.models.gpuBytes > 0);
        CHECK(stats.textures.gpuBytes > 0);
        CHECK(stats.models.loadedTotal == 1);

        // copies share the one asset
        ModelRef copy = model;
        CHECK(model.useCount() == 2);
        ModelRef same = assets.loadModel(MODEL_GUID);
        CHECK(model.useCount() == 3);
        CHECK(assets.stats().models.loadedTotal == 1);

        // the texture is kept by the material, which is kept by the model
        TextureRef texture = assets.loadTexture(ringTextureGuid());
        CHECK(texture.useCount() == 2);
        CHECK(texture.gpu() == ring->textures[0]);

        model.reset();
        copy.reset();
        CHECK(assets.stats().models.perState[static_cast<size_t>(AssetState::Ready)] == 1);
        same.reset();
        stats = assets.stats();
        CHECK(stats.models.perState[static_cast<size_t>(AssetState::Ready)] == 0);
        CHECK(stats.models.unloadedTotal == 1);
        CHECK(stats.models.gpuBytes == 0);
        CHECK(stats.materials.perState[static_cast<size_t>(AssetState::Ready)] == 0);
        CHECK(stats.materials.unloadedTotal == 2);
        // the texture handle we still hold keeps its texture
        CHECK(stats.textures.perState[static_cast<size_t>(AssetState::Ready)] == 1);
        CHECK(texture.ready());
        texture.reset();
        stats = assets.stats();
        CHECK(stats.textures.perState[static_cast<size_t>(AssetState::Ready)] == 0);
        CHECK(stats.textures.unloadedTotal == 1);
        CHECK(stats.textures.gpuBytes == 0);

        // loading it again after the unload works
        ModelRef again = assets.loadModel(MODEL_GUID);
        CHECK(again.ready());
        CHECK(assets.stats().models.loadedTotal == 2);

        FrameStats frameStats;
        assets.publishStats(frameStats);
    }
    // ~CleanRun: gpu.leaks unchanged, no validation message
}

TEST_CASE("AssetManager: handles are harmless when empty, moved, assigned or outliving the manager") {
    CleanRun clean;
    World world;
    world.cookCutout();

    TextureRef empty;
    CHECK_FALSE(empty.valid());
    CHECK(empty.state() == AssetState::Failed);
    CHECK(empty.gpu().isNull());
    CHECK(empty.useCount() == 0);
    empty.reset();
    ModelRef emptyModel;
    CHECK(emptyModel.draws().empty());
    CHECK(MaterialRef{}.data() == MaterialData{});

    ModelRef survivor;
    TextureRef textureSurvivor;
    {
        AssetManager assets(*world.renderer, world.vfs);
        ModelRef a = assets.loadModel(MODEL_GUID);
        ModelRef b = std::move(a);
        CHECK_FALSE(a.valid()); // NOLINT(bugprone-use-after-move)
        CHECK(b.useCount() == 1);
        ModelRef c;
        c = b;
        CHECK(b.useCount() == 2);
        c = c; // NOLINT(clang-diagnostic-self-assign-overloaded)
        CHECK(b.useCount() == 2);
        c = ModelRef{};
        CHECK(b.useCount() == 1);
        survivor = b;
        textureSurvivor = assets.loadTexture(ringTextureGuid());
        CHECK(survivor.ready());
    }
    // the manager is gone: its resources too
    CHECK(survivor.state() == AssetState::Failed);
    CHECK(survivor.draws().empty());
    CHECK(textureSurvivor.gpu().isNull());
    survivor.reset();
    textureSurvivor.reset();
}

TEST_CASE("AssetManager: a material keeps its texture and a missing texture does not fail the material") {
    CleanRun clean;
    World world;
    world.cookCutout();
    AssetManager assets(*world.renderer, world.vfs);

    MaterialRef ring = assets.loadMaterial(modelMaterialGuid(MODEL_GUID, 0));
    REQUIRE(ring.ready());
    CHECK(ring.data().alphaMode == AlphaMode::Mask);
    CHECK_FALSE(ring.baseColor().isNull());
    CHECK(assets.stats().textures.perState[static_cast<size_t>(AssetState::Ready)] == 1);
    ring.reset();
    CHECK(assets.stats().textures.perState[static_cast<size_t>(AssetState::Ready)] == 0);

    // a material that names a texture which does not exist: Ready, without a texture
    MaterialData broken;
    broken.textures[static_cast<size_t>(MaterialTexture::BaseColor)] = *Guid::parse("ffeeddccbbaa99887766554433221100");
    const Guid brokenGuid = *Guid::parse("0102030405060708090a0b0c0d0e0f10");
    world.write(AssetType::Material, brokenGuid, writeMaterialPayload(broken));
    MaterialRef material = assets.loadMaterial(brokenGuid);
    CHECK(material.ready());
    CHECK(material.baseColor().isNull());
    CHECK(assets.stats().textures.perState[static_cast<size_t>(AssetState::Failed)] == 1);
}

// ---------------------------------------------------------------------------------------------------------------------------------
// Task 3.6b: asynchronous loading

namespace {

// Makes the cutout assets plus a few that fail: a material whose texture is missing, and a cooked file that is garbage.
struct AsyncAssets {
    Guid brokenMaterial = *Guid::parse("0102030405060708090a0b0c0d0e0f10");
    Guid garbage = *Guid::parse("a0a1a2a3a4a5a6a7a8a9aaabacadaeaf");
    Guid unknown = *Guid::parse("00112233445566778899aabbccddeeff");

    explicit AsyncAssets(World &world) {
        world.cookCutout();
        MaterialData broken;
        broken.textures[static_cast<size_t>(MaterialTexture::BaseColor)] = *Guid::parse("ffeeddccbbaa99887766554433221100");
        world.write(AssetType::Material, brokenMaterial, writeMaterialPayload(broken));
        std::string error;
        REQUIRE_MESSAGE(world.vfs.writeFile(cookedPath(garbage), std::string(100, 'Z'), &error), error);
    }
};

// update() until nothing is pending, with a bound so a bug fails instead of hanging.
int updateUntilIdle(AssetManager &assets) {
    int updates = 0;
    while (assets.busy() && updates < 100000) {
        assets.update();
        ++updates;
        std::this_thread::yield();
    }
    return updates;
}

} // namespace

TEST_CASE("AssetManager async: a load returns Queued at once and update uploads it") {
    CleanRun clean;
    World world;
    AsyncAssets files(world);
    JobSystem jobs(2);
    AssetManager assets(*world.renderer, world.vfs, {.jobs = &jobs});

    ModelRef model = assets.loadModel(MODEL_GUID);
    REQUIRE(model.valid());
    CHECK(model.state() == AssetState::Queued); // nothing changes state except update()
    CHECK(assets.busy());
    CHECK(model.draws().size() == 1); // the fallback cube meanwhile
    TextureRef missing = assets.loadTexture(files.unknown);
    CHECK(missing.state() == AssetState::Queued);

    CHECK(updateUntilIdle(assets) > 0);
    CHECK(model.ready());
    CHECK(missing.state() == AssetState::Failed);
    REQUIRE(model.draws().size() == 2);
    CHECK_FALSE(world.renderer->materialDesc(model.draws()[0].material)->textures[0].isNull()); // the material and its texture came through update() as well
    const AssetManagerStats stats = assets.stats();
    CHECK(stats.models.perState[static_cast<size_t>(AssetState::Ready)] == 1);
    CHECK(stats.materials.perState[static_cast<size_t>(AssetState::Ready)] == 2);
    CHECK(stats.textures.perState[static_cast<size_t>(AssetState::Ready)] == 1);

    // an asset dropped while it is queued is never uploaded
    ModelRef second = assets.loadModel(MODEL_GUID);
    CHECK(second.ready()); // cache hit
    TextureRef garbage = assets.loadTexture(files.garbage);
    garbage.reset();
    assets.finishLoading();
    CHECK_FALSE(assets.busy());
    CHECK(assets.stats().textures.unloadedTotal == 1); // the dropped garbage texture
    CHECK(assets.stats().textures.perState[static_cast<size_t>(AssetState::Failed)] == 1); // only `missing`
}

TEST_CASE("AssetManager async: the upload budget limits each update and every asset still arrives") {
    CleanRun clean;
    World world;
    AsyncAssets files(world);
    JobSystem jobs(1);
    jobs.setSingleThreaded(true); // the reads run inside the load calls, so the first update() sees them all
    AssetManager assets(*world.renderer, world.vfs, {.jobs = &jobs, .uploadBudgetBytes = 1});

    ModelRef model = assets.loadModel(MODEL_GUID);
    TextureRef texture = assets.loadTexture(ringTextureGuid());
    assets.update();
    AssetManagerStats stats = assets.stats();
    CHECK(stats.lastUpdateDeferred == 1); // two assets with data, a budget of one byte: one per update
    CHECK(stats.lastUpdateUploadedBytes > 0);
    CHECK(model.ready()); // asked first, uploaded first
    CHECK(texture.state() == AssetState::Loading); // read, waiting
    const int64_t modelBytes = stats.models.gpuBytes;
    CHECK(stats.lastUpdateUploadedBytes == modelBytes);

    int guard = 0;
    while (assets.busy() && guard++ < 100) {
        assets.update();
        const AssetManagerStats now = assets.stats();
        CHECK(now.lastUpdateUploadedBytes <= std::max(modelBytes, now.textures.gpuBytes)); // never more than one big asset
    }
    CHECK(texture.ready());
    CHECK(world.renderer->materialDesc(model.draws()[0].material)->textures[0] == texture.gpu());

    // a generous budget takes everything in one go
    assets.setUploadBudget(1ll << 30);
    ModelRef missing = assets.loadModel(files.unknown);
    CHECK(missing.state() == AssetState::Queued);
    assets.update();
    CHECK(missing.state() == AssetState::Failed);
}

TEST_CASE("AssetManager async: unloads while jobs run and handles that outlive the manager are harmless") {
    CleanRun clean;
    World world;
    AsyncAssets files(world);
    JobSystem jobs(2);
    ModelRef survivor;
    TextureRef queuedSurvivor;
    for (int round = 0; round < 20; ++round) {
        AssetManager assets(*world.renderer, world.vfs, {.jobs = &jobs});
        {
            ModelRef model = assets.loadModel(MODEL_GUID); // dropped while its job may still run
            TextureRef texture = assets.loadTexture(ringTextureGuid());
        }
        if (round % 3 == 0) {
            assets.update();
        }
        survivor = assets.loadModel(MODEL_GUID);
        queuedSurvivor = assets.loadTexture(ringTextureGuid());
    } // ~AssetManager waits for the jobs with handles still alive
    CHECK(survivor.state() == AssetState::Failed);
    CHECK(queuedSurvivor.gpu().isNull());
}

TEST_CASE("AssetManager async: a seeded stress run ends in the same state threaded single threaded and synchronous") {
    CleanRun clean;
    World world;
    AsyncAssets files(world);
    const std::vector<Guid> guids = {MODEL_GUID,
                                     modelMaterialGuid(MODEL_GUID, 0),
                                     modelMaterialGuid(MODEL_GUID, 1),
                                     ringTextureGuid(),
                                     files.brokenMaterial,
                                     files.garbage,
                                     files.unknown};

    // what is left after the operations: every held handle with its state, and the totals per state
    const auto run = [&](JobSystem *jobs, bool singleThreaded, int operations, uint64_t seed) {
        if (jobs != nullptr) {
            jobs->setSingleThreaded(singleThreaded);
        }
        AssetManager assets(*world.renderer, world.vfs, {.jobs = jobs, .uploadBudgetBytes = 2048});
        std::mt19937_64 random(seed);
        std::vector<TextureRef> textures;
        std::vector<MaterialRef> materials;
        std::vector<ModelRef> models;
        const auto pick = [&](size_t count) { return static_cast<size_t>(random() % count); };
        const auto dropOne = [&](auto &pool) {
            if (!pool.empty()) {
                pool.erase(pool.begin() + static_cast<std::ptrdiff_t>(pick(pool.size())));
            }
        };
        for (int i = 0; i < operations; ++i) {
            const Guid guid = guids[pick(guids.size())];
            switch (pick(10)) {
            case 0:
            case 1: textures.push_back(assets.loadTexture(guid)); break;
            case 2:
            case 3: materials.push_back(assets.loadMaterial(guid)); break;
            case 4:
            case 5: models.push_back(assets.loadModel(guid)); break;
            case 6: dropOne(textures); break;
            case 7: dropOne(materials); break;
            case 8: dropOne(models); break;
            case 9: // copy one, and look at a model's draws like a renderer would
                if (!models.empty()) {
                    const ModelRef copy = models[pick(models.size())];
                    CHECK_FALSE(copy.draws().empty());
                }
                break;
            }
            if (i % 7 == 0) {
                assets.update();
            }
            // pools stay small enough that things get unloaded
            while (textures.size() > 12) { textures.erase(textures.begin()); }
            while (materials.size() > 12) { materials.erase(materials.begin()); }
            while (models.size() > 6) { models.erase(models.begin()); }
        }
        assets.finishLoading();
        std::string result;
        const auto describe = [&](const char *kind, const AssetRef &ref) {
            result += std::string(kind) + " " + ref.guid().toString() + " " + assetStateName(ref.state()) + " uses " +
                      std::to_string(ref.useCount()) + "\n";
        };
        for (const TextureRef &ref : textures) { describe("texture", ref); }
        for (const MaterialRef &ref : materials) { describe("material", ref); }
        for (const ModelRef &ref : models) {
            describe("model", ref);
            CHECK(ref.draws().size() == (ref.ready() ? 2u : 1u));
        }
        const AssetManagerStats stats = assets.stats();
        for (const AssetTypeStats *type : {&stats.textures, &stats.materials, &stats.models}) {
            for (const int64_t count : type->perState) { result += std::to_string(count) + " "; }
            result += "bytes " + std::to_string(type->gpuBytes) + "\n";
        }
        CHECK_FALSE(assets.busy());
        return result;
    };

    const int operations = 10000;
    JobSystem jobs(0);
    const std::string threaded = run(&jobs, false, operations, 12345);
    const std::string single = run(&jobs, true, operations, 12345);
    const std::string synchronous = run(nullptr, false, operations, 12345);
    CHECK_FALSE(threaded.empty());
    CHECK(threaded == single);
    CHECK(threaded == synchronous);
    // another seed gives another (but again agreeing) state
    CHECK(run(&jobs, false, 2000, 777) == run(nullptr, false, 2000, 777));
}

// ---------------------------------------------------------------------------------------------------------------------------------
// Task 3.7: hot reload

namespace {

// Cooks the PNG of cutout.glb again as another kind (a BC4 mask instead of BC7 colour: another format, another size) under the same GUID.
void recookRingTexture(World &world, TextureKind kind) {
    std::string error;
    ModelData model;
    ModelMaterials materials;
    REQUIRE_MESSAGE(importModel(world.vfs, "project://models/cutout.glb", {}, &model, nullptr, &error, &materials, MODEL_GUID), error);
    TextureImportSettings settings;
    settings.kind = kind;
    TextureAssetInfo info;
    std::vector<uint8_t> chain;
    REQUIRE_MESSAGE(importTextureBytes(materials.images[0].bytes, "ring", settings, false, &info, &chain, nullptr, &error), error);
    world.write(AssetType::Texture, ringTextureGuid(), writeTexturePayload(info, chain));
}

} // namespace

TEST_CASE("AssetManager reload: a texture is replaced in the same handle and the old one is retired") {
    CleanRun clean;
    World world;
    world.cookCutout();
    AssetManager assets(*world.renderer, world.vfs);
    TextureRef texture = assets.loadTexture(ringTextureGuid());
    REQUIRE(texture.ready());
    const TextureHandle before = texture.gpu();
    const int64_t bytesBefore = assets.stats().textures.gpuBytes;

    recookRingTexture(world, TextureKind::Mask);
    assets.reload(ringTextureGuid());
    CHECK(texture.ready());
    CHECK_FALSE(texture.gpu() == before); // a new GPU texture
    const AssetManagerStats stats = assets.stats();
    CHECK(stats.reloadedTotal == 1);
    CHECK(stats.reloadFailedTotal == 0);
    CHECK(stats.textures.gpuBytes < bytesBefore); // BC4 is half the size of BC7
    CHECK(stats.textures.loadedTotal == 1);       // a reload is not a load
    CHECK(texture.useCount() == 1);

    // a GUID nobody loaded is ignored
    assets.reload(*Guid::parse("00112233445566778899aabbccddeeff"));
    CHECK(assets.stats().reloadedTotal == 1);
    // the validation layer and gpu.leaks are checked when `clean` goes: the old texture must have been destroyed exactly once
}

TEST_CASE("AssetManager reload: a damaged cooked file keeps the old version and a missing one can be loaded later") {
    CleanRun clean;
    World world;
    AsyncAssets files(world);
    AssetManager assets(*world.renderer, world.vfs);
    TextureRef texture = assets.loadTexture(ringTextureGuid());
    REQUIRE(texture.ready());
    const TextureHandle before = texture.gpu();

    std::string error;
    REQUIRE_MESSAGE(world.vfs.writeFile(cookedPath(ringTextureGuid()), std::string(200, 'Q'), &error), error);
    assets.reload(ringTextureGuid());
    CHECK(texture.ready());
    CHECK(texture.gpu() == before);
    CHECK(assets.stats().reloadFailedTotal == 1);
    CHECK(assets.stats().reloadedTotal == 0);

    // an asset that failed because its cooked file was missing is loaded by a reload once the file exists
    TextureRef late = assets.loadTexture(files.unknown);
    CHECK(late.state() == AssetState::Failed);
    recookRingTexture(world, TextureKind::Color);
    world.write(AssetType::Texture, files.unknown, [&] {
        std::vector<uint8_t> bytes;
        const auto cooked = world.vfs.readFile(cookedPath(ringTextureGuid()), &error);
        REQUIRE(cooked.has_value());
        const auto parsed = readCooked(*cooked, &error);
        REQUIRE(parsed.has_value());
        bytes.assign(parsed->payload.begin(), parsed->payload.end());
        return bytes;
    }());
    assets.reload(files.unknown);
    CHECK(late.ready());
    CHECK_FALSE(late.gpu().isNull());
    CHECK(assets.stats().textures.perState[static_cast<size_t>(AssetState::Failed)] == 0);
}

TEST_CASE("AssetManager reload: a model brings its materials and textures along, also through the job system") {
    CleanRun clean;
    World world;
    world.cookCutout();
    JobSystem jobs(2);
    AssetManager assets(*world.renderer, world.vfs, {.jobs = &jobs});
    ModelRef model = assets.loadModel(MODEL_GUID);
    assets.finishLoading();
    REQUIRE(model.ready());
    const MeshHandle meshBefore = model.draws()[0].mesh;
    const TextureHandle textureBefore = world.renderer->materialDesc(model.draws()[0].material)->textures[0];
    REQUIRE_FALSE(textureBefore.isNull());

    recookRingTexture(world, TextureKind::Mask);
    assets.reload(MODEL_GUID);
    CHECK(assets.busy());
    CHECK(model.ready()); // the old version stays in use meanwhile
    CHECK(model.draws().size() == 2);
    assets.finishLoading();
    CHECK_FALSE(assets.busy());
    CHECK(model.ready());
    CHECK(assets.stats().reloadedTotal == 4); // the model, its two materials, the texture
    CHECK(assets.stats().reloadFailedTotal == 0);
    CHECK_FALSE(model.draws()[0].mesh == meshBefore);
    CHECK_FALSE(world.renderer->materialDesc(model.draws()[0].material)->textures[0] == textureBefore);
    CHECK(world.renderer->materialDesc(model.draws()[1].material)->textures[0].isNull());
    CHECK(world.renderer->materialDesc(model.draws()[0].material)->alphaCutoff == doctest::Approx(0.5f));

    // asking again while a reload is under way ends in one more reload, not a crash or a lost request
    assets.reload(MODEL_GUID);
    assets.reload(MODEL_GUID);
    assets.finishLoading();
    CHECK(model.ready());
    CHECK(assets.stats().reloadedTotal >= 8);
}
