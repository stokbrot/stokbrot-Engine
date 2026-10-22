// Lit shading (Task 5.2): the PBR shader against a CPU reference of the same BRDF, the sRGB path, blend sorting and the light counters.
#include "stok/core/frame_stats.hpp"
#include "stok/core/vfs.hpp"
#include "stok/gpu/gpu_device.hpp"
#include "stok/render/camera.hpp"
#include "stok/render/renderer.hpp"
#include "stok/render/test_scene.hpp"

#include <doctest/doctest.h>
#include <glm/glm.hpp>
#include <nlohmann/json.hpp>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <memory>
#include <string>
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

struct TempDir {
    fs::path path;
    TempDir() {
        static std::atomic<int> counter{0};
        path = fs::temp_directory_path() / ("stok_pbr_test_" + std::to_string(counter++) + "_" +
                                            std::to_string(fs::file_time_type::clock::now().time_since_epoch().count()));
        fs::create_directories(path);
    }
    ~TempDir() {
        std::error_code ignored;
        fs::remove_all(path, ignored);
    }
};

struct Scene {
    TempDir cache;
    Vfs vfs;
    std::unique_ptr<GpuDevice> device;
    std::unique_ptr<Renderer> renderer;
    explicit Scene(uint32_t width, uint32_t height) {
        std::string error;
        REQUIRE_MESSAGE(vfs.mountFolder("engine", STOK_TEST_ENGINE_ASSETS, 0, false, &error), error);
        REQUIRE_MESSAGE(vfs.mountFolder("cache", cache.path, 0, true, &error), error);
        device = GpuDevice::create({}, &error);
        REQUIRE_MESSAGE(device != nullptr, error);
        renderer = Renderer::create(*device, {.width = width, .height = height, .vfs = &vfs}, &error);
        REQUIRE_MESSAGE(renderer != nullptr, error);
    }
    std::vector<float> hdr() {
        std::vector<float> rgba;
        std::string error;
        REQUIRE_MESSAGE(renderer->readLastHdrCapture(&rgba, &error), error);
        return rgba;
    }
    nlohmann::json stats() {
        FrameStats stats;
        renderer->reportStats(stats);
        const fs::path file = cache.path / "stats.json";
        std::string error;
        REQUIRE_MESSAGE(stats.writeJson(file, &error), error);
        std::ifstream in(file);
        return nlohmann::json::parse(in)["counters"];
    }
};

int srgbEncode(float linear) {
    const float v = linear <= 0.0031308f ? linear * 12.92f : 1.055f * std::pow(linear, 1.0f / 2.4f) - 0.055f;
    return static_cast<int>(std::lround(v * 255.0f));
}

// ---- the CPU reference: the formulas of shaders/lib/brdf.slang and shaders/pbr.slang, in double precision ----

constexpr double PI = 3.14159265358979323846;
using vec3 = glm::dvec3;

struct RefMaterial {
    vec3 base;
    double metallic;
    double roughness;
};

vec3 referenceBrdf(const vec3 &n, const vec3 &v, const vec3 &l, const RefMaterial &m) {
    const vec3 h = glm::normalize(v + l);
    const double nDotL = glm::clamp(glm::dot(n, l), 0.0, 1.0);
    const double nDotV = std::max(glm::dot(n, v), 1e-4);
    const double nDotH = glm::clamp(glm::dot(n, h), 0.0, 1.0);
    const double vDotH = glm::clamp(glm::dot(v, h), 0.0, 1.0);
    const double alpha = std::max(m.roughness * m.roughness, 0.002);
    const double a2 = alpha * alpha;
    const vec3 f0 = glm::mix(vec3(0.04), m.base, m.metallic);
    const vec3 f = f0 + (vec3(1.0) - f0) * std::pow(1.0 - vDotH, 5.0);
    const vec3 diffuse = (vec3(1.0) - f) * (1.0 - m.metallic) * m.base / PI;
    const double d = nDotH * nDotH * (a2 - 1.0) + 1.0;
    const double distribution = a2 / (PI * d * d);
    const double gv = nDotL * std::sqrt(nDotV * nDotV * (1.0 - a2) + a2);
    const double gl = nDotV * std::sqrt(nDotL * nDotL * (1.0 - a2) + a2);
    const double visibility = 0.5 / std::max(gv + gl, 1e-5);
    return diffuse + f * (distribution * visibility);
}

vec3 referenceShade(const vec3 &p, const vec3 &n, const vec3 &camera, const RefMaterial &m, const std::vector<RenderLight> &lights,
                    const vec3 &ambient, double exposure) {
    const vec3 v = glm::normalize(camera - p);
    vec3 color(0.0);
    for (const RenderLight &light : lights) {
        const vec3 direction(light.direction[0], light.direction[1], light.direction[2]);
        const vec3 radiance = vec3(light.color[0], light.color[1], light.color[2]) * static_cast<double>(light.intensity);
        vec3 l;
        double attenuation = 1.0;
        if (light.type == LightType::Directional) {
            l = -glm::normalize(direction);
        } else {
            const vec3 toLight = vec3(light.position[0], light.position[1], light.position[2]) - p;
            const double distanceSquared = std::max(glm::dot(toLight, toLight), 1e-8);
            l = toLight / std::sqrt(distanceSquared);
            if (light.range > 0.0f) {
                const double ratio = distanceSquared / (static_cast<double>(light.range) * light.range);
                const double window = glm::clamp(1.0 - ratio * ratio, 0.0, 1.0);
                attenuation = window * window;
            }
            attenuation /= distanceSquared;
            if (light.type == LightType::Spot) {
                const double outer = glm::radians(std::clamp(static_cast<double>(light.outerConeDegrees), 0.1, 89.9));
                const double inner = std::min(glm::radians(std::max(static_cast<double>(light.innerConeDegrees), 0.0)), outer);
                const double scale = 1.0 / std::max(0.001, std::cos(inner) - std::cos(outer));
                const double cone = glm::clamp(glm::dot(glm::normalize(direction), -l) * scale - std::cos(outer) * scale, 0.0, 1.0);
                attenuation *= cone * cone;
            }
        }
        const double nDotL = glm::clamp(glm::dot(n, l), 0.0, 1.0);
        if (nDotL > 0.0) {
            color += referenceBrdf(n, v, l, m) * radiance * (attenuation * nDotL);
        }
    }
    color += ambient * m.base * (1.0 - m.metallic);
    return color * exposure;
}

} // namespace

TEST_CASE("PBR: lit pixels of four spheres match the CPU reference of the BRDF within 1 percent") {
    CleanRun clean;
    constexpr uint32_t SIZE = 256;
    Scene scene(SIZE, SIZE);
    std::string error;
    const MeshHandle mesh = scene.renderer->createMesh(makeUvSphere(0.5f, 160, 80), "reference_sphere", &error);
    REQUIRE_MESSAGE(!mesh.isNull(), error);

    struct Sphere {
        glm::vec2 xy;
        RefMaterial material;
    };
    const Sphere spheres[] = {{{-0.6f, -0.6f}, {{0.8, 0.3, 0.2}, 0.0, 0.6}},
                              {{0.6f, -0.6f}, {{0.9, 0.7, 0.3}, 1.0, 0.5}},
                              {{-0.6f, 0.6f}, {{0.2, 0.5, 0.8}, 0.5, 0.8}},
                              {{0.6f, 0.6f}, {{0.5, 0.5, 0.5}, 0.0, 0.4}}};
    std::vector<MeshDraw> draws;
    for (const Sphere &sphere : spheres) {
        MaterialDesc desc;
        for (int c = 0; c < 3; ++c) {
            desc.baseColor[c] = static_cast<float>(sphere.material.base[c]);
        }
        desc.metallic = static_cast<float>(sphere.material.metallic);
        desc.roughness = static_cast<float>(sphere.material.roughness);
        MeshDraw draw;
        draw.mesh = mesh;
        draw.material = scene.renderer->createMaterial(desc, "reference_material", &error);
        REQUIRE_MESSAGE(!draw.material.isNull(), error);
        draw.model[12] = sphere.xy.x;
        draw.model[13] = sphere.xy.y;
        draws.push_back(draw);
    }

    RenderLight sun;
    sun.type = LightType::Directional;
    sun.direction[0] = 0.4f;
    sun.direction[1] = -0.6f;
    sun.direction[2] = -0.7f;
    sun.intensity = 3.0f;
    RenderLight lamp;
    lamp.type = LightType::Point;
    lamp.position[0] = -4.0f;
    lamp.position[1] = 4.0f;
    lamp.position[2] = 4.0f;
    lamp.color[1] = 0.9f;
    lamp.color[2] = 0.8f;
    lamp.intensity = 60.0f;
    lamp.range = 0.0f;
    RenderLight spot;
    spot.type = LightType::Spot;
    spot.position[0] = 3.0f;
    spot.position[1] = 3.0f;
    spot.position[2] = 4.0f;
    spot.direction[0] = -3.0f;
    spot.direction[1] = -3.0f;
    spot.direction[2] = -4.0f;
    spot.intensity = 80.0f;
    spot.range = 20.0f;
    spot.innerConeDegrees = 10.0f;
    spot.outerConeDegrees = 25.0f;
    const std::vector<RenderLight> lights = {sun, lamp, spot};
    const vec3 ambient(0.05, 0.05, 0.06);
    const double exposure = 0.8;

    Camera camera;
    camera.fovY = glm::radians(40.0f);
    camera.position = {0.0f, 0.0f, 5.0f};
    camera.target = {0.0f, 0.0f, 0.0f};
    const glm::mat4 viewProjection = cameraViewProjection(camera, 1.0f);
    RenderView view{.clearColor = {0.0f, 0.0f, 0.0f, 1.0f}};
    std::copy(&viewProjection[0][0], &viewProjection[0][0] + 16, view.list.camera.viewProjection);
    std::copy(&camera.position[0], &camera.position[0] + 3, view.list.camera.position);
    view.list.draws = draws;
    view.list.lights = lights;
    for (int c = 0; c < 3; ++c) {
        view.list.ambient[c] = static_cast<float>(ambient[c]);
    }
    view.exposure = static_cast<float>(exposure);
    scene.renderer->renderFrame(view, true);
    const std::vector<float> hdr = scene.hdr();
    REQUIRE(hdr.size() == static_cast<size_t>(SIZE) * SIZE * 4);

    const glm::dmat4 inverse = glm::inverse(glm::dmat4(viewProjection));
    const vec3 eye(camera.position);
    auto project = [&](const vec3 &world) {
        const glm::dvec4 clip = glm::dmat4(viewProjection) * glm::dvec4(world, 1.0);
        return glm::dvec2((clip.x / clip.w * 0.5 + 0.5) * SIZE, (clip.y / clip.w * 0.5 + 0.5) * SIZE);
    };
    static const glm::dvec2 OFFSETS[5] = {{0.0, 0.0}, {-0.5, 0.3}, {0.5, -0.3}, {0.3, 0.6}, {-0.3, -0.6}};
    int samples = 0;
    double worst = 0.0;
    for (const Sphere &sphere : spheres) {
        const vec3 center(sphere.xy.x, sphere.xy.y, 0.0);
        const glm::dvec2 centerPixel = project(center);
        const double radiusPixels = std::abs(project(center + vec3(0.5, 0.0, 0.0)).x - centerPixel.x);
        for (const glm::dvec2 &offset : OFFSETS) {
            const int px = static_cast<int>(std::floor(centerPixel.x + offset.x * radiusPixels * 0.8));
            const int py = static_cast<int>(std::floor(centerPixel.y + offset.y * radiusPixels * 0.8));
            // the ray through the centre of the pixel, hitting the exact sphere
            const glm::dvec4 farPoint = inverse * glm::dvec4((px + 0.5) / SIZE * 2.0 - 1.0, (py + 0.5) / SIZE * 2.0 - 1.0, 1.0, 1.0);
            const vec3 direction = glm::normalize(vec3(farPoint) / farPoint.w - eye);
            const vec3 oc = eye - center;
            const double b = glm::dot(oc, direction);
            const double discriminant = b * b - (glm::dot(oc, oc) - 0.25);
            REQUIRE_MESSAGE(discriminant > 0.0, "the sample pixel (" << px << ", " << py << ") misses its sphere");
            const vec3 p = eye + direction * (-b - std::sqrt(discriminant));
            const vec3 n = glm::normalize(p - center);
            const vec3 expected = referenceShade(p, n, eye, sphere.material, lights, ambient, exposure);
            const float *actual = &hdr[(static_cast<size_t>(py) * SIZE + static_cast<size_t>(px)) * 4];
            for (int c = 0; c < 3; ++c) {
                const double difference = std::abs(actual[c] - expected[c]) / std::max(expected[c], 0.02);
                worst = std::max(worst, difference);
                CHECK_MESSAGE(difference < 0.01, "pixel (" << px << ", " << py << ") channel " << c << ": GPU " << actual[c] << ", reference " << expected[c]);
            }
            ++samples;
        }
    }
    CHECK(samples == 20);
    MESSAGE("largest relative difference over 20 pixels: " << worst);
}

TEST_CASE("PBR: sRGB - a 0.5 linear albedo and an sRGB texture of 0.5 both read back as the predicted byte") {
    CleanRun clean;
    Scene scene(32, 24);
    std::string error;
    const MeshHandle cube = scene.renderer->createMesh(makeColorCube(), "cube", &error);
    REQUIRE_MESSAGE(!cube.isNull(), error);

    // 0.5 in linear light is sRGB byte 188; the sRGB texel that decodes to (about) 0.5 is 188 too
    MaterialDesc factor;
    factor.baseColor[0] = factor.baseColor[1] = factor.baseColor[2] = 0.5f;
    TextureData texel;
    texel.width = texel.height = 1;
    texel.format = GpuFormat::Rgba8Srgb;
    texel.pixels = {188, 188, 188, 255};
    texel.generateMips = false;
    const TextureHandle texture = scene.renderer->createTexture(texel, "grey_188", &error);
    REQUIRE_MESSAGE(!texture.isNull(), error);
    MaterialDesc textured;
    textured.textures[static_cast<size_t>(MaterialTextureSlot::BaseColor)] = texture;

    const int expected = srgbEncode(0.5f);
    CHECK(expected == 188);
    for (const MaterialDesc &desc : {factor, textured}) {
        const MaterialHandle material = scene.renderer->createMaterial(desc, "grey", &error);
        REQUIRE_MESSAGE(!material.isNull(), error);
        const MeshDraw draws[] = {{.mesh = cube, .material = material}};
        RenderView view{.clearColor = {0.0f, 0.0f, 0.0f, 1.0f}}; // lit view: ambient radiance 1 and no lights make the colour the albedo itself
        makeTestCubeViewProjection(32.0f / 24.0f, view.list.camera.viewProjection);
        view.list.draws = draws;
        view.list.ambient[0] = view.list.ambient[1] = view.list.ambient[2] = 1.0f;
        scene.renderer->renderFrame(view, true);
        ImageRgba8 picture;
        REQUIRE_MESSAGE(scene.renderer->readLastCapture(&picture, &error), error);
        const uint8_t *pixel = &picture.pixels[(12 * static_cast<size_t>(picture.width) + 16) * 4];
        for (int c = 0; c < 3; ++c) {
            CHECK_MESSAGE(std::abs(static_cast<int>(pixel[c]) - expected) <= 1, "channel " << c << " is " << static_cast<int>(pixel[c]) << ", expected " << expected);
        }
        scene.renderer->destroyMaterial(material);
    }
}

TEST_CASE("PBR: blend panes are composited back to front whatever order they are submitted in") {
    CleanRun clean;
    constexpr uint32_t WIDTH = 96, HEIGHT = 64;
    Scene scene(WIDTH, HEIGHT);
    std::string error;
    TestScene test;
    REQUIRE_MESSAGE(buildTestScene(*scene.renderer, "transparent", &test, &error), error);
    REQUIRE(test.draws.size() == 4); // the wall, then three panes nearest first
    REQUIRE(test.lights.empty());

    const glm::mat4 viewProjection = cameraViewProjection(test.camera, static_cast<float>(WIDTH) / HEIGHT);
    auto center = [&](const std::vector<MeshDraw> &draws) {
        RenderView view{.clearColor = {0.0f, 0.0f, 0.0f, 1.0f}};
        std::copy(&viewProjection[0][0], &viewProjection[0][0] + 16, view.list.camera.viewProjection);
        std::copy(&test.camera.position[0], &test.camera.position[0] + 3, view.list.camera.position);
        view.list.draws = draws;
        scene.renderer->renderFrame(view, true);
        const std::vector<float> hdr = scene.hdr();
        const float *p = &hdr[((HEIGHT / 2) * static_cast<size_t>(WIDTH) + WIDTH / 2) * 4];
        return glm::vec3(p[0], p[1], p[2]);
    };

    // wall 0.8 grey, then red (alpha 0.5), green, blue (nearest) over it
    glm::vec3 expected(0.8f);
    expected = expected * 0.5f + glm::vec3(1, 0, 0) * 0.5f;
    expected = expected * 0.5f + glm::vec3(0, 1, 0) * 0.5f;
    expected = expected * 0.5f + glm::vec3(0, 0, 1) * 0.5f;

    const glm::vec3 submitted = center(test.draws);
    std::vector<MeshDraw> reversed = test.draws;
    std::reverse(reversed.begin(), reversed.end());
    const glm::vec3 other = center(reversed);
    for (int c = 0; c < 3; ++c) {
        CHECK_MESSAGE(submitted[c] == doctest::Approx(expected[c]).epsilon(0.01), "channel " << c << " submitted nearest first");
        CHECK_MESSAGE(other[c] == doctest::Approx(expected[c]).epsilon(0.01), "channel " << c << " submitted farthest first");
    }
    const nlohmann::json counters = scene.stats();
    CHECK(counters["render.draws.opaque"] == 1);
    CHECK(counters["render.draws.blend"] == 3);
}

TEST_CASE("PBR: every light of a lit frame is counted and the ones over the limit are dropped") {
    CleanRun clean;
    Scene scene(32, 24);
    std::string error;
    TestScene test;
    REQUIRE_MESSAGE(buildTestScene(*scene.renderer, "spheres", &test, &error), error);
    REQUIRE(test.lights.size() == 2);
    RenderView view;
    view.list.draws = test.draws;
    view.list.lights = test.lights;
    scene.renderer->renderFrame(view, false);
    scene.renderer->renderFrame(view, false);
    nlohmann::json counters = scene.stats();
    CHECK(counters["render.lights.shaded"] == 4);
    CHECK(counters["render.lights.dropped"] == 0);
    CHECK(counters["render.draws.opaque"] == 49);
    CHECK(counters["render.sceneBufferBytes"] > 0);

    const std::vector<RenderLight> many(MAX_SHADED_LIGHTS + 4, test.lights[1]);
    view.list.lights = many;
    scene.renderer->renderFrame(view, false);
    counters = scene.stats();
    CHECK(counters["render.lights.shaded"] == 4 + MAX_SHADED_LIGHTS);
    CHECK(counters["render.lights.dropped"] == 4);

    view.debugView = DebugView::BaseColor; // the unlit view shades nothing
    scene.renderer->renderFrame(view, false);
    counters = scene.stats();
    CHECK(counters["render.lights.shaded"] == 4 + MAX_SHADED_LIGHTS);
}
