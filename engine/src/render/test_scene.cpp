// Hand-made test geometry and camera (see stok/render/test_scene.hpp).
#include "stok/render/test_scene.hpp"

#include <glm/gtc/matrix_transform.hpp>
#include <imgui.h>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <format>

namespace stok {

MeshData makeColorCube(float halfSize) {
    struct Face {
        float normal[3];
        float u[3];
        float v[3]; // u x v = normal, so the corners below go counter-clockwise seen from outside
    };
    static const Face FACES[6] = {
        {{1, 0, 0}, {0, 1, 0}, {0, 0, 1}}, {{-1, 0, 0}, {0, 0, 1}, {0, 1, 0}},
        {{0, 1, 0}, {0, 0, 1}, {1, 0, 0}}, {{0, -1, 0}, {1, 0, 0}, {0, 0, 1}},
        {{0, 0, 1}, {1, 0, 0}, {0, 1, 0}}, {{0, 0, -1}, {0, 1, 0}, {1, 0, 0}},
    };
    static const float CORNERS[4][2] = {{-1, -1}, {1, -1}, {1, 1}, {-1, 1}};

    MeshData mesh;
    for (const Face &face : FACES) {
        const uint32_t first = static_cast<uint32_t>(mesh.vertices.size());
        for (const auto &corner : CORNERS) {
            MeshVertex vertex{};
            for (int axis = 0; axis < 3; ++axis) {
                vertex.position[axis] = halfSize * (face.normal[axis] + corner[0] * face.u[axis] +
                                                    corner[1] * face.v[axis]);
                vertex.normal[axis] = face.normal[axis];
            }
            vertex.uv[0] = corner[0] * 0.5f + 0.5f;
            vertex.uv[1] = 0.5f - corner[1] * 0.5f;
            mesh.vertices.push_back(vertex);
        }
        for (const uint32_t offset : {0u, 1u, 2u, 0u, 2u, 3u}) {
            mesh.indices.push_back(first + offset);
        }
    }
    return mesh;
}

MeshData makeUvSphere(float radius, uint32_t segments, uint32_t rings) {
    constexpr float PI = 3.14159265358979f;
    MeshData mesh;
    for (uint32_t ring = 0; ring <= rings; ++ring) {
        const float theta = PI * static_cast<float>(ring) / static_cast<float>(rings);
        for (uint32_t segment = 0; segment <= segments; ++segment) {
            const float phi =
                2.0f * PI * static_cast<float>(segment) / static_cast<float>(segments);
            const float n[3] = {std::sin(theta) * std::cos(phi), std::cos(theta),
                                std::sin(theta) * std::sin(phi)};
            MeshVertex vertex{};
            for (int axis = 0; axis < 3; ++axis) {
                vertex.position[axis] = radius * n[axis];
                vertex.normal[axis] = n[axis];
            }
            vertex.uv[0] = static_cast<float>(segment) / static_cast<float>(segments);
            vertex.uv[1] = static_cast<float>(ring) / static_cast<float>(rings);
            vertex.tangent[0] = -std::sin(phi);
            vertex.tangent[1] = 0.0f;
            vertex.tangent[2] = std::cos(phi);
            vertex.tangent[3] = 1.0f;
            mesh.vertices.push_back(vertex);
        }
    }
    const uint32_t stride = segments + 1;
    for (uint32_t ring = 0; ring < rings; ++ring) {
        for (uint32_t segment = 0; segment < segments; ++segment) {
            const uint32_t a = ring * stride + segment, b = a + stride, c = a + 1, d = b + 1;
            for (const uint32_t index : {a, c, b, b, c, d}) {
                mesh.indices.push_back(index);
            }
        }
    }
    return mesh;
}

void makeTestCubeViewProjection(float aspect, float out[16]) {
    // view = rotate about Y by -45 degrees, then about X by 35.264 degrees (the isometric angle),
    // then the camera looks down -Z
    constexpr float PI = 3.14159265358979f;
    const float yaw = -45.0f * PI / 180.0f;
    const float pitch = std::atan(1.0f / std::sqrt(2.0f));
    const float cy = std::cos(yaw), sy = std::sin(yaw), cp = std::cos(pitch), sp = std::sin(pitch);
    // rows of R = Rx(pitch) * Ry(yaw); a point p goes to R * p (x right, y up, z towards the
    // viewer)
    const float r[3][3] = {{cy, 0, sy}, {sp * sy, cp, -sp * cy}, {-cp * sy, sp, cp * cy}};
    const float scale = 1.0f;
    // orthographic: x / aspect, y flipped for Vulkan, reversed-Z depth 0.5 + z * 0.25 (nearer is
    // larger; it stays inside 0..1)
    const float rows[4][3] = {
        {scale * r[0][0] / aspect, scale * r[0][1] / aspect, scale * r[0][2] / aspect},
        {-scale * r[1][0], -scale * r[1][1], -scale * r[1][2]},
        {0.25f * r[2][0], 0.25f * r[2][1], 0.25f * r[2][2]},
        {0, 0, 0},
    };
    for (int column = 0; column < 4; ++column) {
        for (int row = 0; row < 4; ++row) {
            float value = 0.0f;
            if (column < 3) {
                value = rows[row][column];
            } else if (row == 2) {
                value = 0.5f;
            } else if (row == 3) {
                value = 1.0f;
            }
            out[column * 4 + row] = value;
        }
    }
}

namespace {

// A flat-coloured draw has a material of its own (it lives until the renderer is destroyed);
// without a colour the draw uses the default material and the face colours of makeColorCube.
MeshDraw drawOf(Renderer &renderer, MeshHandle mesh, const glm::vec3 &position,
                const glm::vec3 &scale, const float *color = nullptr) {
    const glm::mat4 model = glm::scale(glm::translate(glm::mat4(1.0f), position), scale);
    MeshDraw draw;
    draw.mesh = mesh;
    std::memcpy(draw.model, &model[0][0], sizeof(draw.model));
    if (color != nullptr) {
        MaterialDesc desc;
        std::copy(color, color + 3, desc.baseColor);
        draw.material = renderer.createMaterial(desc, "test_scene.flat", nullptr);
    } else {
        draw.axisColors = true; // the face colours of makeColorCube
    }
    return draw;
}

} // namespace

TextureData makeCheckerTexture(uint32_t cells, uint32_t cellPixels, GpuFormat format) {
    TextureData data;
    data.width = data.height = cells * cellPixels;
    data.format = format;
    data.pixels.resize(static_cast<size_t>(data.width) * data.height * 4);
    for (uint32_t y = 0; y < data.height; ++y) {
        for (uint32_t x = 0; x < data.width; ++x) {
            const uint8_t value = ((x / cellPixels + y / cellPixels) % 2 == 0) ? 255 : 0;
            uint8_t *p = &data.pixels[(static_cast<size_t>(y) * data.width + x) * 4];
            p[0] = p[1] = p[2] = value;
            p[3] = 255;
        }
    }
    return data;
}

void drawUiTestWindow() {
    static bool checked = true;
    static float slider = 0.35f;
    static const float PLOT[] = {0.2f, 0.5f, 0.35f, 0.8f, 0.6f, 0.9f, 0.45f, 0.7f};
    ImGui::SetNextWindowPos(ImVec2(8.0f, 8.0f));
    ImGui::SetNextWindowSize(ImVec2(236.0f, 184.0f));
    ImGui::Begin("Stokbrot Engine", nullptr,
                 ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoResize |
                     ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoScrollbar);
    ImGui::Text("UI overlay test window");
    ImGui::TextDisabled("disabled text");
    ImGui::Separator();
    ImGui::Button("Button");
    ImGui::SameLine();
    ImGui::Checkbox("Checkbox", &checked);
    ImGui::SliderFloat("Slider", &slider, 0.0f, 1.0f);
    ImGui::ProgressBar(0.6f, ImVec2(-1.0f, 0.0f));
    ImGui::PlotLines("##plot", PLOT, 8, 0, nullptr, 0.0f, 1.0f, ImVec2(-1.0f, 36.0f));
    ImGui::End();
}

const std::vector<std::string> &testSceneNames() {
    static const std::vector<std::string> NAMES = {"overlap_a",     "overlap_b",
                                                   "convention",    "textured_mips",
                                                   "bindless_8",    "spheres",
                                                   "transparent",   "shadows",
                                                   "local_shadows", "viewmodel",
                                                   "hidden_owner",  "skinned",
                                                   "stress_draws",  "occluder_city",
                                                   "lod_field",     "motion",
                                                   "taa",           "many_lights",
                                                   "decals",        "many_decals",
                                                   "particles",     "many_particles",
                                                   "gtao",          "probes",
                                                   "ssr",           "fog",
                                                   "dof",           "motion_blur"};
    return NAMES;
}

bool buildTestScene(Renderer &renderer, const std::string &name, TestScene *out,
                    std::string *error) {
    TestScene scene;
    scene.camera.fovY = glm::radians(50.0f);
    scene.camera.nearPlane = 0.1f;
    scene.camera.farPlane = 50.0f;
    if (name == "overlap_a" || name == "overlap_b") {
        const MeshHandle cube = renderer.createMesh(makeColorCube(), "overlap_cube", error);
        if (cube.isNull()) {
            return false;
        }
        const MeshDraw nearCube = drawOf(renderer, cube, {0.0f, 0.0f, 0.0f}, {1.0f, 1.0f, 1.0f});
        const MeshDraw farCube = drawOf(renderer, cube, {0.1f, 0.05f, -1.5f}, {1.6f, 1.6f, 1.6f});
        if (name == "overlap_a") {
            scene.draws = {nearCube, farCube}; // the far cube is drawn last: without a depth test
                                               // it would cover the near one
            scene.camera.position = {3.0f, 2.5f, 5.0f};
        } else {
            scene.draws = {farCube, nearCube};
            scene.camera.position = {-3.0f, 2.5f, 4.0f};
        }
        scene.camera.target = {0.3f, 0.2f, -0.5f};
    } else if (name == "convention") {
        static const float RED[3] = {1, 0, 0}, GREEN[3] = {0, 1, 0}, BLUE[3] = {0, 0, 1};
        const MeshHandle red = renderer.createMesh(makeColorCube(), "axis_x", error);
        const MeshHandle green = renderer.createMesh(makeColorCube(), "axis_y", error);
        const MeshHandle blue = renderer.createMesh(makeColorCube(), "axis_z", error);
        if (red.isNull() || green.isNull() || blue.isNull()) {
            return false;
        }
        // unit cubes stretched to bars 2 long and 0.2 thick, from the origin along each axis
        scene.draws = {drawOf(renderer, red, {1.0f, 0.0f, 0.0f}, {2.0f, 0.2f, 0.2f}, RED),
                       drawOf(renderer, green, {0.0f, 1.0f, 0.0f}, {0.2f, 2.0f, 0.2f}, GREEN),
                       drawOf(renderer, blue, {0.0f, 0.0f, 1.0f}, {0.2f, 0.2f, 2.0f}, BLUE)};
        scene.camera.position = {3.0f, 2.5f, 4.5f};
        scene.camera.target = {0.5f, 0.6f, 0.5f};
    } else if (name == "textured_mips") {
        const TextureHandle checker =
            renderer.createTexture(makeCheckerTexture(8, 8), "checker", error);
        if (checker.isNull()) {
            return false;
        }
        // a 60 x 60 m ground plane (the quad faces +Z, so turn it to face +Y) repeating the checker
        // 30 x 30 times
        const glm::mat4 model =
            glm::scale(glm::rotate(glm::mat4(1.0f), glm::radians(-90.0f), glm::vec3(1, 0, 0)),
                       glm::vec3(60.0f));
        QuadDraw ground;
        ground.texture = checker;
        ground.sampler = SamplerKind::LinearMipNearest;
        std::memcpy(ground.model, &model[0][0], sizeof(ground.model));
        ground.uvScale[0] = ground.uvScale[1] = 30.0f;
        scene.quads = {ground};
        scene.camera.position = {0.0f, 1.2f, 4.0f};
        scene.camera.target = {0.0f, 0.0f, -10.0f};
    } else if (name == "bindless_8") {
        static const float COLORS[8][3] = {{1, 0, 0}, {0, 1, 0}, {0.2f, 0.3f, 1}, {1, 1, 0},
                                           {0, 1, 1}, {1, 0, 1}, {1, 0.5f, 0},    {1, 1, 1}};
        TextureHandle textures[8];
        for (int i = 0; i < 8; ++i) {
            TextureData data =
                makeCheckerTexture(static_cast<uint32_t>(i) + 1,
                                   32 / (static_cast<uint32_t>(i) + 1), GpuFormat::Rgba8Srgb);
            for (size_t p = 0; p + 3 < data.pixels.size();
                 p += 4) { // white -> the colour of the texture, black stays black
                for (int c = 0; c < 3; ++c) {
                    data.pixels[p + static_cast<size_t>(c)] = static_cast<uint8_t>(
                        data.pixels[p + static_cast<size_t>(c)] * COLORS[i][c]);
                }
            }
            data.generateMips = false;
            textures[i] = renderer.createTexture(data, std::format("bindless_{}", i), error);
            if (textures[i].isNull()) {
                return false;
            }
        }
        static constexpr int ORDER[8] = {5, 2, 7, 0, 3, 6, 1, 4}; // not the creation order
        for (const int i : ORDER) {
            const float x = (static_cast<float>(i % 4) - 1.5f) * 1.2f;
            const float y = (0.5f - static_cast<float>(i / 4)) * 1.2f;
            const glm::mat4 model = glm::translate(glm::mat4(1.0f), glm::vec3(x, y, 0.0f));
            QuadDraw quad;
            quad.texture = textures[i];
            quad.sampler = SamplerKind::Nearest;
            std::memcpy(quad.model, &model[0][0], sizeof(quad.model));
            scene.quads.push_back(quad);
        }
        scene.camera.position = {0.0f, 0.0f, 5.0f};
        scene.camera.target = {0.0f, 0.0f, 0.0f};
    } else if (name == "spheres") {
        const MeshHandle sphere = renderer.createMesh(makeUvSphere(0.45f), "pbr_sphere", error);
        if (sphere.isNull()) {
            return false;
        }
        for (int row = 0; row < 7; ++row) {
            for (int column = 0; column < 7; ++column) {
                MaterialDesc desc;
                desc.baseColor[0] = 0.9f;
                desc.baseColor[1] = 0.45f;
                desc.baseColor[2] = 0.2f;
                desc.metallic = static_cast<float>(column) / 6.0f;
                desc.roughness = 0.05f + 0.95f * static_cast<float>(row) / 6.0f;
                MeshDraw draw;
                draw.mesh = sphere;
                draw.material = renderer.createMaterial(
                    desc, std::format("pbr_sphere_{}_{}", column, row), error);
                if (draw.material.isNull()) {
                    return false;
                }
                const glm::mat4 model = glm::translate(
                    glm::mat4(1.0f), glm::vec3(static_cast<float>(column) - 3.0f,
                                               static_cast<float>(row) - 3.0f, 0.0f));
                std::memcpy(draw.model, &model[0][0], sizeof(draw.model));
                scene.draws.push_back(draw);
            }
        }
        scene.camera.fovY = glm::radians(30.0f);
        scene.camera.position = {0.0f, 0.0f, 13.0f};
        scene.camera.target = {0.0f, 0.0f, 0.0f};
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
        scene.lights = {sun, lamp};
        scene.ambient[0] = 0.05f;
        scene.ambient[1] = 0.05f;
        scene.ambient[2] = 0.06f;
        scene.ownLighting = true;
    } else if (name ==
               "stress_draws") { // Task 10.0: 100 x 100 cubes with 4 materials, none culled (there
                                 // is no culling yet); the perf benchmark's draw-count load
        const MeshHandle cube = renderer.createMesh(makeColorCube(0.6f), "stress_cube", error);
        if (cube.isNull()) {
            return false;
        }
        MaterialHandle materials[4];
        for (int m = 0; m < 4; ++m) {
            MaterialDesc desc;
            desc.baseColor[0] = 0.3f + 0.2f * static_cast<float>(m);
            desc.baseColor[1] = 0.6f - 0.1f * static_cast<float>(m);
            desc.baseColor[2] = 0.4f;
            desc.metallic = 0.25f * static_cast<float>(m);
            desc.roughness = 0.4f + 0.15f * static_cast<float>(m);
            materials[m] =
                renderer.createMaterial(desc, std::format("stress_material_{}", m), error);
            if (materials[m].isNull()) {
                return false;
            }
        }
        for (int z = 0; z < 100; ++z) {
            for (int x = 0; x < 100; ++x) {
                MeshDraw draw;
                draw.mesh = cube;
                draw.material = materials[(x + 2 * z) % 4];
                const glm::mat4 model = glm::translate(
                    glm::mat4(1.0f), glm::vec3(2.0f * static_cast<float>(x) - 99.0f, 0.0f,
                                               2.0f * static_cast<float>(z) - 99.0f));
                std::memcpy(draw.model, &model[0][0], sizeof(draw.model));
                scene.draws.push_back(draw);
            }
        }
        scene.camera.farPlane = 600.0f;
        scene.camera.position = {0.0f, 14.0f, 120.0f};
        scene.camera.target = {0.0f, 0.0f, 0.0f};
        RenderLight sun;
        sun.type = LightType::Directional;
        sun.direction[0] = 0.4f;
        sun.direction[1] = -0.6f;
        sun.direction[2] = -0.7f;
        sun.intensity = 3.0f;
        scene.lights = {sun};
        scene.ambient[0] = 0.05f;
        scene.ambient[1] = 0.05f;
        scene.ambient[2] = 0.06f;
        scene.ownLighting = true;
    } else if (name == "occluder_city") { // Task 10.4: 100 x 100 cubes in rows, two long walls in
                                          // front of most of them; the occlusion benchmark's load
        const MeshHandle cube = renderer.createMesh(makeColorCube(0.6f), "city_cube", error);
        const MeshHandle wallMesh = renderer.createMesh(makeColorCube(0.5f), "city_wall", error);
        if (cube.isNull() || wallMesh.isNull()) {
            return false;
        }
        MaterialDesc cubeDesc;
        cubeDesc.baseColor[0] = 0.7f;
        cubeDesc.baseColor[1] = 0.5f;
        cubeDesc.baseColor[2] = 0.3f;
        const MaterialHandle cubeMaterial =
            renderer.createMaterial(cubeDesc, "city_cube_material", error);
        MaterialDesc wallDesc;
        wallDesc.baseColor[0] = wallDesc.baseColor[1] = wallDesc.baseColor[2] = 0.5f;
        wallDesc.roughness = 0.8f;
        const MaterialHandle wallMaterial =
            renderer.createMaterial(wallDesc, "city_wall_material", error);
        if (cubeMaterial.isNull() || wallMaterial.isNull()) {
            return false;
        }
        for (int z = 0; z < 100; ++z) {
            for (int x = 0; x < 100; ++x) {
                MeshDraw draw;
                draw.mesh = cube;
                draw.material = cubeMaterial;
                const glm::mat4 model = glm::translate(
                    glm::mat4(1.0f), glm::vec3(2.0f * static_cast<float>(x) - 99.0f, 0.0f,
                                               2.0f * static_cast<float>(z) - 150.0f));
                std::memcpy(draw.model, &model[0][0], sizeof(draw.model));
                scene.draws.push_back(draw);
            }
        }
        for (const float wallZ :
             {30.0f, -40.0f}) { // the cubes behind a wall are hidden from the start camera
            MeshDraw wall;
            wall.mesh = wallMesh;
            wall.material = wallMaterial;
            const glm::mat4 model =
                glm::scale(glm::translate(glm::mat4(1.0f), glm::vec3(0.0f, 20.0f, wallZ)),
                           glm::vec3(260.0f, 40.0f, 2.0f));
            std::memcpy(wall.model, &model[0][0], sizeof(wall.model));
            scene.draws.push_back(wall);
        }
        scene.camera.farPlane = 600.0f;
        scene.camera.position = {0.0f, 6.0f, 60.0f};
        scene.camera.target = {0.0f, 6.0f, 0.0f};
        RenderLight sun;
        sun.type = LightType::Directional;
        sun.direction[0] = 0.4f;
        sun.direction[1] = -0.6f;
        sun.direction[2] = -0.7f;
        sun.intensity = 3.0f;
        scene.lights = {sun};
        scene.ambient[0] = 0.05f;
        scene.ambient[1] = 0.05f;
        scene.ambient[2] = 0.06f;
        scene.ownLighting = true;
    } else if (name == "lod_field") { // Task 10.5: 40 x 40 finely tessellated spheres from near to
                                      // far, three levels of detail each
        constexpr uint32_t SEGMENTS = 96, RINGS = 48;
        constexpr float RADIUS = 0.45f;
        constexpr float PI = 3.14159265358979f;
        MeshData data = makeUvSphere(RADIUS, SEGMENTS, RINGS);
        const std::vector<uint32_t> level0 = data.indices;
        MeshLod lods[2];
        for (uint32_t level = 1; level <= 2;
             ++level) { // every 2nd or 4th ring and segment of the same vertices
            const uint32_t step = 1u << level;
            lods[level - 1].firstIndex = static_cast<uint32_t>(data.indices.size());
            for (uint32_t ring = 0; ring < RINGS; ring += step) {
                for (uint32_t segment = 0; segment < SEGMENTS; segment += step) {
                    const uint32_t a0 = ring * (SEGMENTS + 1) + segment;
                    const uint32_t a1 = a0 + step;
                    const uint32_t b0 = (ring + step) * (SEGMENTS + 1) + segment;
                    const uint32_t b1 = b0 + step;
                    for (const uint32_t index : {a0, a1, b0, b0, a1, b1}) {
                        data.indices.push_back(index);
                    }
                }
            }
            lods[level - 1].indexCount =
                static_cast<uint32_t>(data.indices.size()) - lods[level - 1].firstIndex;
            lods[level - 1].error =
                RADIUS * (1.0f - std::cos(PI * static_cast<float>(step) /
                                          static_cast<float>(RINGS) * 0.5f)); // the chord's sag
        }
        const MeshHandle sphere = renderer.createMesh(data, "lod_sphere", error);
        MaterialDesc desc;
        desc.baseColor[0] = 0.8f;
        desc.baseColor[1] = 0.5f;
        desc.baseColor[2] = 0.3f;
        desc.roughness = 0.5f;
        const MaterialHandle material = sphere.isNull()
                                            ? MaterialHandle{}
                                            : renderer.createMaterial(desc, "lod_material", error);
        if (sphere.isNull() || material.isNull()) {
            return false;
        }
        for (int z = 0; z < 40; ++z) {
            for (int x = 0; x < 40; ++x) {
                MeshDraw draw;
                draw.mesh = sphere;
                draw.material = material;
                draw.indexCount = static_cast<uint32_t>(level0.size());
                draw.lodCount = 2;
                draw.lods[0] = lods[0];
                draw.lods[1] = lods[1];
                const glm::mat4 model =
                    glm::translate(glm::mat4(1.0f), glm::vec3(1.2f * static_cast<float>(x) - 23.4f,
                                                              0.0f, -6.0f * static_cast<float>(z)));
                std::memcpy(draw.model, &model[0][0], sizeof(draw.model));
                scene.draws.push_back(draw);
            }
        }
        scene.camera.farPlane = 600.0f;
        scene.camera.position = {0.0f, 4.0f, 8.0f};
        scene.camera.target = {0.0f, 0.0f, -60.0f};
        RenderLight sun;
        sun.type = LightType::Directional;
        sun.direction[0] = 0.4f;
        sun.direction[1] = -0.6f;
        sun.direction[2] = -0.7f;
        sun.intensity = 3.0f;
        scene.lights = {sun};
        scene.ambient[0] = 0.05f;
        scene.ambient[1] = 0.05f;
        scene.ambient[2] = 0.06f;
        scene.ownLighting = true;
    } else if (name == "transparent") {
        const MeshHandle box = renderer.createMesh(makeColorCube(), "transparent_box", error);
        if (box.isNull()) {
            return false;
        }
        MaterialDesc wallDesc;
        wallDesc.emissive[0] = wallDesc.emissive[1] = wallDesc.emissive[2] = 0.8f;
        wallDesc.baseColor[0] = wallDesc.baseColor[1] = wallDesc.baseColor[2] = 0.0f;
        MeshDraw wall;
        wall.mesh = box;
        wall.material = renderer.createMaterial(wallDesc, "transparent_wall", error);
        const glm::mat4 wallModel =
            glm::scale(glm::translate(glm::mat4(1.0f), glm::vec3(0.0f, 0.0f, -2.0f)),
                       glm::vec3(6.0f, 4.0f, 0.1f));
        std::memcpy(wall.model, &wallModel[0][0], sizeof(wall.model));
        // three panes at different depths and offsets: every pair overlaps in a part of the
        // picture. Submitted nearest first.
        static const float COLORS[3][3] = {
            {0.0f, 0.0f, 1.0f}, {0.0f, 1.0f, 0.0f}, {1.0f, 0.0f, 0.0f}};
        scene.draws.push_back(wall);
        for (int i = 0; i < 3; ++i) {
            MaterialDesc desc;
            desc.alphaMode = MaterialAlphaMode::Blend;
            desc.baseColor[0] = desc.baseColor[1] = desc.baseColor[2] = 0.0f;
            desc.baseColor[3] = 0.5f;
            std::copy(COLORS[i], COLORS[i] + 3, desc.emissive);
            MeshDraw pane;
            pane.mesh = box;
            pane.material =
                renderer.createMaterial(desc, std::format("transparent_pane_{}", i), error);
            if (wall.material.isNull() || pane.material.isNull()) {
                return false;
            }
            const float z =
                1.2f - 0.6f * static_cast<float>(i); // i = 0 is the nearest, then it gets farther
            const glm::mat4 model =
                glm::scale(glm::translate(glm::mat4(1.0f),
                                          glm::vec3(-0.8f + 0.8f * static_cast<float>(i), 0.0f, z)),
                           glm::vec3(2.0f, 2.0f, 0.05f));
            std::memcpy(pane.model, &model[0][0], sizeof(pane.model));
            scene.draws.push_back(pane);
        }
        scene.camera.position = {0.0f, 0.0f, 8.0f};
        scene.camera.target = {0.0f, 0.0f, 0.0f};
        scene.ownLighting =
            true; // no lights, no ambient: the emissive colours are the whole picture
    } else if (name == "motion") {
        // Task 11.1: a still box and one that moved 0.1 m to the right since the last frame, on a
        // ground; the camera turned a little to the left
        const MeshHandle box = renderer.createMesh(makeColorCube(), "motion_box", error);
        if (box.isNull()) {
            return false;
        }
        MaterialDesc groundDesc;
        groundDesc.baseColor[0] = groundDesc.baseColor[1] = groundDesc.baseColor[2] = 0.5f;
        const MaterialHandle ground = renderer.createMaterial(groundDesc, "motion_ground", error);
        if (ground.isNull()) {
            return false;
        }
        auto add = [&](const glm::vec3 &position, const glm::vec3 &size,
                       const glm::vec3 &previousPosition, MaterialHandle material) {
            MeshDraw draw;
            draw.mesh = box;
            draw.material = material;
            const glm::mat4 model = glm::scale(glm::translate(glm::mat4(1.0f), position), size);
            const glm::mat4 previous =
                glm::scale(glm::translate(glm::mat4(1.0f), previousPosition), size);
            std::memcpy(draw.model, &model[0][0], sizeof(draw.model));
            std::memcpy(draw.previousModel, &previous[0][0], sizeof(draw.previousModel));
            draw.flags |= DRAW_CASTS_SHADOW;
            scene.draws.push_back(draw);
        };
        add({0.0f, -0.1f, 0.0f}, {20.0f, 0.2f, 20.0f}, {0.0f, -0.1f, 0.0f}, ground);
        add({-1.2f, 0.5f, 0.0f}, {1.0f, 1.0f, 1.0f}, {-1.2f, 0.5f, 0.0f}, {});
        add({1.2f, 0.5f, 0.0f}, {1.0f, 1.0f, 1.0f}, {1.1f, 0.5f, 0.0f}, {});
        scene.draws[1].axisColors = scene.draws[2].axisColors = true;
        scene.camera.position = {0.0f, 2.5f, 5.0f};
        scene.camera.target = {0.0f, 0.5f, 0.0f};
        Camera previous = scene.camera;
        previous.target = {0.04f, 0.5f, 0.0f}; // it looked a little further right a frame ago
        scene.previousCamera = previous;
    } else if (name == "dof" || name == "motion_blur") {
        // Task 13.2b (decision 129): a ground and a row of boxes going away from the camera. `dof`
        // is a wide-open 85 mm lens focused on the third box; `motion_blur` has the camera moved
        // 0.3 m to the right since the last frame and the second box moved 0.6 m on its own
        const bool blur = name == "motion_blur";
        const MeshHandle box = renderer.createMesh(makeColorCube(), "fx_box", error);
        if (box.isNull()) {
            return false;
        }
        MaterialDesc groundDesc;
        groundDesc.baseColor[0] = groundDesc.baseColor[1] = groundDesc.baseColor[2] = 0.5f;
        const MaterialHandle ground = renderer.createMaterial(groundDesc, "fx_ground", error);
        if (ground.isNull()) {
            return false;
        }
        auto add = [&](const glm::vec3 &position, const glm::vec3 &size,
                       const glm::vec3 &previousPosition, MaterialHandle material) {
            MeshDraw draw;
            draw.mesh = box;
            draw.material = material;
            const glm::mat4 model = glm::scale(glm::translate(glm::mat4(1.0f), position), size);
            const glm::mat4 previous =
                glm::scale(glm::translate(glm::mat4(1.0f), previousPosition), size);
            std::memcpy(draw.model, &model[0][0], sizeof(draw.model));
            std::memcpy(draw.previousModel, &previous[0][0], sizeof(draw.previousModel));
            draw.flags |= DRAW_CASTS_SHADOW;
            scene.draws.push_back(draw);
        };
        add({0.0f, -0.1f, 0.0f}, {80.0f, 0.2f, 80.0f}, {0.0f, -0.1f, 0.0f}, ground);
        const float zs[] = {3.0f, 0.0f, -3.0f, -8.0f, -14.0f, -22.0f, -30.0f};
        for (int i = 0; i < 7; ++i) {
            const float x = (i % 2 == 0) ? -0.9f : 0.9f;
            const glm::vec3 position(x, 0.5f, zs[i]);
            glm::vec3 previous = position;
            if (blur && i == 1) {
                previous.x -= 0.6f;
            }
            add(position, {1.0f, 1.0f, 1.0f}, previous, {});
            scene.draws.back().axisColors = true;
        }
        scene.camera.fovY = glm::radians(40.0f);
        scene.camera.position = {0.0f, 1.6f, 5.0f};
        scene.camera.target = {0.0f, 0.6f, -10.0f};
        scene.camera.farPlane = 100.0f;
        scene.focusDistance = 13.0f; // the box at z = -8
        scene.focalLength = 0.085f;
        scene.aperture = 1.0f;
        if (blur) {
            Camera previous = scene.camera;
            previous.position.x -= 0.3f;
            previous.target.x -= 0.3f;
            scene.previousCamera = previous;
        }
    } else if (name == "taa") {
        // Task 11.2: what aliases: thin poles leaning at different angles, a fence of thin slats
        // and fine stripes on a wall, under the sun
        const MeshHandle box = renderer.createMesh(makeColorCube(), "taa_box", error);
        if (box.isNull()) {
            return false;
        }
        MaterialDesc lightDesc;
        lightDesc.baseColor[0] = lightDesc.baseColor[1] = lightDesc.baseColor[2] = 0.8f;
        MaterialDesc darkDesc;
        darkDesc.baseColor[0] = 0.1f;
        darkDesc.baseColor[1] = 0.15f;
        darkDesc.baseColor[2] = 0.3f;
        const MaterialHandle light = renderer.createMaterial(lightDesc, "taa_light", error);
        const MaterialHandle dark = light.isNull()
                                        ? MaterialHandle{}
                                        : renderer.createMaterial(darkDesc, "taa_dark", error);
        if (light.isNull() || dark.isNull()) {
            return false;
        }
        auto add = [&](MaterialHandle material, const glm::vec3 &position, const glm::vec3 &size,
                       float rollDegrees) {
            MeshDraw draw;
            draw.mesh = box;
            draw.material = material;
            const glm::mat4 model =
                glm::scale(glm::rotate(glm::translate(glm::mat4(1.0f), position),
                                       glm::radians(rollDegrees), glm::vec3(0.0f, 0.0f, 1.0f)),
                           size);
            std::memcpy(draw.model, &model[0][0], sizeof(draw.model));
            scene.draws.push_back(draw);
        };
        add(light, {0.0f, -0.1f, -5.0f}, {30.0f, 0.2f, 30.0f}, 0.0f); // ground
        for (int i = 0; i < 24; ++i) {                                // the striped wall behind
            add(i % 2 == 0 ? dark : light, {-3.0f + 0.25f * static_cast<float>(i), 1.5f, -6.0f},
                {0.25f, 3.0f, 0.1f}, 0.0f);
        }
        for (int i = 0; i < 9; ++i) { // leaning poles
            add(dark, {-2.4f + 0.6f * static_cast<float>(i), 1.0f, -2.0f}, {0.03f, 2.2f, 0.03f},
                -24.0f + 6.0f * static_cast<float>(i));
        }
        for (int i = 0; i < 30; ++i) { // a fence of thin slats
            add(light, {-3.0f + 0.2f * static_cast<float>(i), 0.4f, 0.0f}, {0.04f, 0.8f, 0.04f},
                0.0f);
        }
        add(light, {0.0f, 0.75f, 0.0f}, {6.2f, 0.04f, 0.04f}, 0.0f); // its rail
        scene.camera.position = {0.3f, 1.4f, 4.0f};
        scene.camera.target = {0.0f, 0.9f, -3.0f};
    } else if (name == "shadows") {
        // a long ground with boxes, a pole and a sphere at growing distances, so every cascade has
        // casters; the sun casts shadows
        const MeshHandle box = renderer.createMesh(makeColorCube(), "shadows_box", error);
        const MeshHandle sphere =
            box.isNull() ? MeshHandle{}
                         : renderer.createMesh(makeUvSphere(0.5f), "shadows_sphere", error);
        if (box.isNull() || sphere.isNull()) {
            return false;
        }
        MaterialDesc groundDesc;
        groundDesc.baseColor[0] = groundDesc.baseColor[1] = groundDesc.baseColor[2] = 0.55f;
        groundDesc.roughness = 0.9f;
        MaterialDesc objectDesc;
        objectDesc.baseColor[0] = 0.85f;
        objectDesc.baseColor[1] = 0.4f;
        objectDesc.baseColor[2] = 0.2f;
        objectDesc.roughness = 0.6f;
        const MaterialHandle groundMaterial =
            renderer.createMaterial(groundDesc, "shadows_ground", error);
        const MaterialHandle objectMaterial =
            groundMaterial.isNull() ? MaterialHandle{}
                                    : renderer.createMaterial(objectDesc, "shadows_object", error);
        if (groundMaterial.isNull() || objectMaterial.isNull()) {
            return false;
        }
        auto add = [&](MeshHandle mesh, MaterialHandle material, const glm::vec3 &position,
                       const glm::vec3 &size) {
            MeshDraw draw;
            draw.mesh = mesh;
            draw.material = material;
            const glm::mat4 model = glm::scale(glm::translate(glm::mat4(1.0f), position), size);
            std::memcpy(draw.model, &model[0][0], sizeof(draw.model));
            scene.draws.push_back(draw);
        };
        add(box, groundMaterial, {0.0f, -0.1f, -60.0f}, {80.0f, 0.2f, 200.0f});
        static const float DEPTHS[6] = {0.0f, -5.0f, -12.0f, -24.0f, -45.0f, -80.0f};
        for (int i = 0; i < 6; ++i) {
            const float side = (i % 2 == 0) ? -2.5f : 2.5f;
            const float scale = 1.0f + 0.8f * static_cast<float>(i);
            add(box, objectMaterial, {side, scale * 0.5f, DEPTHS[i]}, {scale, scale, scale});
            add(sphere, objectMaterial, {-side, scale, DEPTHS[i] - 3.0f},
                {scale * 1.6f, scale * 1.6f, scale * 1.6f});
        }
        add(box, objectMaterial, {0.0f, 2.0f, -2.0f},
            {0.12f, 4.0f, 0.12f}); // a thin pole: its shadow is a few texels wide
        scene.camera.fovY = glm::radians(50.0f);
        scene.camera.position = {0.0f, 4.0f, 10.0f};
        scene.camera.target = {0.0f, 1.0f, -12.0f};
        scene.camera.farPlane = 300.0f;
        RenderLight sun;
        sun.type = LightType::Directional;
        sun.direction[0] = 0.5f;
        sun.direction[1] = -0.7f;
        sun.direction[2] = -0.35f;
        sun.intensity = 3.0f;
        sun.castsShadows = true;
        scene.lights = {sun};
        scene.ambient[0] = 0.05f;
        scene.ambient[1] = 0.05f;
        scene.ambient[2] = 0.06f;
        scene.ownLighting = true;
    } else if (name == "local_shadows") {
        // a ground, a box, a pillar and a sphere lit by a spot light and a point light that both
        // cast shadows (the shadow atlas); no sun
        const MeshHandle box = renderer.createMesh(makeColorCube(), "local_shadows_box", error);
        const MeshHandle sphere =
            box.isNull() ? MeshHandle{}
                         : renderer.createMesh(makeUvSphere(0.5f), "local_shadows_sphere", error);
        if (box.isNull() || sphere.isNull()) {
            return false;
        }
        MaterialDesc groundDesc;
        groundDesc.baseColor[0] = groundDesc.baseColor[1] = groundDesc.baseColor[2] = 0.6f;
        groundDesc.roughness = 0.9f;
        MaterialDesc objectDesc;
        objectDesc.baseColor[0] = 0.85f;
        objectDesc.baseColor[1] = 0.45f;
        objectDesc.baseColor[2] = 0.25f;
        objectDesc.roughness = 0.6f;
        const MaterialHandle groundMaterial =
            renderer.createMaterial(groundDesc, "local_shadows_ground", error);
        const MaterialHandle objectMaterial =
            groundMaterial.isNull()
                ? MaterialHandle{}
                : renderer.createMaterial(objectDesc, "local_shadows_object", error);
        if (groundMaterial.isNull() || objectMaterial.isNull()) {
            return false;
        }
        auto add = [&](MeshHandle mesh, MaterialHandle material, const glm::vec3 &position,
                       const glm::vec3 &size) {
            MeshDraw draw;
            draw.mesh = mesh;
            draw.material = material;
            const glm::mat4 model = glm::scale(glm::translate(glm::mat4(1.0f), position), size);
            std::memcpy(draw.model, &model[0][0], sizeof(draw.model));
            scene.draws.push_back(draw);
        };
        add(box, groundMaterial, {0.0f, -0.1f, 0.0f}, {20.0f, 0.2f, 20.0f});
        add(box, objectMaterial, {-3.0f, 0.75f, 0.0f}, {1.5f, 1.5f, 1.5f});
        add(box, objectMaterial, {3.0f, 1.5f, -1.0f}, {0.6f, 3.0f, 0.6f});
        add(sphere, objectMaterial, {0.5f, 0.6f, 2.0f}, {1.2f, 1.2f, 1.2f});
        scene.camera.fovY = glm::radians(55.0f);
        scene.camera.position = {0.0f, 7.0f, 9.0f};
        scene.camera.target = {0.0f, 0.0f, 0.0f};
        scene.camera.farPlane = 100.0f;
        RenderLight spot;
        spot.type = LightType::Spot;
        spot.position[0] = -6.0f;
        spot.position[1] = 5.0f;
        spot.position[2] = 3.0f;
        spot.direction[0] = 0.8f;
        spot.direction[1] = -0.7f;
        spot.direction[2] = -0.35f;
        spot.color[0] = 1.0f;
        spot.color[1] = 0.9f;
        spot.color[2] = 0.7f;
        spot.intensity = 160.0f;
        spot.range = 25.0f;
        spot.innerConeDegrees = 25.0f;
        spot.outerConeDegrees = 38.0f;
        spot.castsShadows = true;
        RenderLight bulb;
        bulb.type = LightType::Point;
        bulb.position[0] = 2.0f;
        bulb.position[1] = 3.0f;
        bulb.position[2] = 1.5f;
        bulb.color[0] = 0.6f;
        bulb.color[1] = 0.75f;
        bulb.color[2] = 1.0f;
        bulb.intensity = 45.0f;
        bulb.range = 14.0f;
        bulb.castsShadows = true;
        scene.lights = {spot, bulb};
        scene.ambient[0] = 0.02f;
        scene.ambient[1] = 0.02f;
        scene.ambient[2] = 0.03f;
        scene.ownLighting = true;
    } else if (name == "many_lights") {
        // Task 11.4: a wide ground with 48 pillars and 240 coloured point lights (20 x 12 on a
        // grid, range 7 m, none casts shadows): a pixel is reached by a handful of them, so the
        // loop over all lights is mostly wasted work. 240 stays under MAX_SHADED_LIGHTS, so the
        // clustered and the plain path shade the same lights and their pictures can be compared.
        const MeshHandle box = renderer.createMesh(makeColorCube(), "many_lights_box", error);
        if (box.isNull()) {
            return false;
        }
        MaterialDesc groundDesc;
        groundDesc.baseColor[0] = groundDesc.baseColor[1] = groundDesc.baseColor[2] = 0.7f;
        groundDesc.roughness = 0.8f;
        MaterialDesc pillarDesc;
        pillarDesc.baseColor[0] = pillarDesc.baseColor[1] = pillarDesc.baseColor[2] = 0.8f;
        pillarDesc.roughness = 0.5f;
        const MaterialHandle groundMaterial =
            renderer.createMaterial(groundDesc, "many_lights_ground", error);
        const MaterialHandle pillarMaterial =
            groundMaterial.isNull()
                ? MaterialHandle{}
                : renderer.createMaterial(pillarDesc, "many_lights_pillar", error);
        if (groundMaterial.isNull() || pillarMaterial.isNull()) {
            return false;
        }
        auto add = [&](MaterialHandle material, const glm::vec3 &position, const glm::vec3 &size) {
            MeshDraw draw;
            draw.mesh = box;
            draw.material = material;
            const glm::mat4 model = glm::scale(glm::translate(glm::mat4(1.0f), position), size);
            std::memcpy(draw.model, &model[0][0], sizeof(draw.model));
            scene.draws.push_back(draw);
        };
        add(groundMaterial, {0.0f, -0.1f, 0.0f}, {84.0f, 0.2f, 84.0f});
        for (int row = 0; row < 6; ++row) {
            for (int column = 0; column < 8; ++column) {
                add(pillarMaterial,
                    {-30.0f + 8.0f * static_cast<float>(column), 1.5f,
                     -25.0f + 10.0f * static_cast<float>(row)},
                    {1.0f, 3.0f, 1.0f});
            }
        }
        for (int row = 0; row < 12; ++row) {
            for (int column = 0; column < 20; ++column) {
                RenderLight light;
                light.type = LightType::Point;
                light.position[0] = -38.0f + 4.0f * static_cast<float>(column);
                light.position[1] = 1.5f + 0.5f * static_cast<float>((row + column) % 3);
                light.position[2] = -33.0f + 6.0f * static_cast<float>(row);
                const float hue = static_cast<float>((row * 20 + column) % 7) / 7.0f *
                                  6.2831853f; // seven tints around the colour wheel, kept bright
                light.color[0] = 0.6f + 0.4f * std::cos(hue);
                light.color[1] = 0.6f + 0.4f * std::cos(hue - 2.0944f);
                light.color[2] = 0.6f + 0.4f * std::cos(hue + 2.0944f);
                light.intensity = 25.0f;
                light.range = 7.0f;
                scene.lights.push_back(light);
            }
        }
        scene.camera.fovY = glm::radians(55.0f);
        scene.camera.position = {0.0f, 6.0f, 40.0f};
        scene.camera.target = {0.0f, 1.0f, 0.0f};
        scene.camera.farPlane = 150.0f;
        scene.ambient[0] = 0.02f;
        scene.ambient[1] = 0.02f;
        scene.ambient[2] = 0.03f;
        scene.ownLighting = true;
    } else if (name == "decals" || name == "many_decals") {
        // Task 11.5 (decision 096): a ground, a wall and a pillar with bullet holes, a red splat (a
        // tinted decal), two overlapping holes (the newer one is on top) and one decal that is
        // nearly edge-on to its surface (the angle fade). One sun and one lamp.
        const MeshHandle box = renderer.createMesh(makeColorCube(), "decals_box", error);
        if (box.isNull()) {
            return false;
        }
        MaterialDesc groundDesc;
        groundDesc.baseColor[0] = 0.55f;
        groundDesc.baseColor[1] = 0.5f;
        groundDesc.baseColor[2] = 0.42f;
        groundDesc.roughness = 0.85f;
        MaterialDesc wallDesc;
        wallDesc.baseColor[0] = 0.75f;
        wallDesc.baseColor[1] = 0.72f;
        wallDesc.baseColor[2] = 0.68f;
        wallDesc.roughness = 0.6f;
        const MaterialHandle groundMaterial =
            renderer.createMaterial(groundDesc, "decals_ground", error);
        const MaterialHandle wallMaterial =
            groundMaterial.isNull() ? MaterialHandle{}
                                    : renderer.createMaterial(wallDesc, "decals_wall", error);
        if (groundMaterial.isNull() || wallMaterial.isNull()) {
            return false;
        }
        auto add = [&](MaterialHandle material, const glm::vec3 &position, const glm::vec3 &size) {
            MeshDraw draw;
            draw.mesh = box;
            draw.material = material;
            const glm::mat4 model = glm::scale(glm::translate(glm::mat4(1.0f), position), size);
            std::memcpy(draw.model, &model[0][0], sizeof(draw.model));
            scene.draws.push_back(draw);
        };
        add(groundMaterial, {0.0f, -0.1f, 0.0f}, {20.0f, 0.2f, 20.0f});
        add(wallMaterial, {0.0f, 1.5f, -3.2f}, {8.0f, 3.0f, 0.4f}); // front face at z = -3
        add(wallMaterial, {3.0f, 1.0f, 0.0f},
            {0.8f, 2.0f, 0.8f}); // pillar: faces at x = 2.6 / 3.4, z = -0.4 / 0.4
        // a decal on a surface: `normal` points out of the surface, `size` is the width and height,
        // the box is `depth` deep around the point
        auto decal = [&](const glm::vec3 &point, const glm::vec3 &normal, float size, float spin,
                         float depth) {
            RenderDecal out;
            const glm::vec3 up = std::abs(normal.y) > 0.9f ? glm::vec3(0.0f, 0.0f, -1.0f)
                                                           : glm::vec3(0.0f, 1.0f, 0.0f);
            const glm::vec3 x = glm::normalize(glm::cross(up, normal));
            const glm::vec3 y = glm::cross(normal, x);
            const glm::vec3 xs = std::cos(spin) * x + std::sin(spin) * y;
            const glm::vec3 ys = -std::sin(spin) * x + std::cos(spin) * y;
            const glm::mat4 model(glm::vec4(xs * size, 0.0f), glm::vec4(ys * size, 0.0f),
                                  glm::vec4(normal * depth, 0.0f), glm::vec4(point, 1.0f));
            std::memcpy(out.model, &model[0][0], sizeof(out.model));
            return out;
        };
        if (name == "many_decals") {
            // the benchmark: 960 decals (480 on the wall, 480 on the floor) in a fixed
            // pseudo-random pattern, so many overlap
            uint32_t state = 12345u;
            auto next = [&state]() {
                state = state * 1664525u + 1013904223u;
                return static_cast<float>(state >> 8) / static_cast<float>(1u << 24);
            };
            for (int i = 0; i < 480; ++i) {
                scene.decals.push_back(decal({-3.8f + 7.6f * next(), 0.2f + 2.6f * next(), -3.0f},
                                             {0, 0, 1}, 0.25f + 0.4f * next(), 6.28f * next(),
                                             0.4f));
            }
            for (int i = 0; i < 480; ++i) {
                scene.decals.push_back(decal({-6.0f + 12.0f * next(), 0.0f, -2.8f + 7.0f * next()},
                                             {0, 1, 0}, 0.25f + 0.5f * next(), 6.28f * next(),
                                             0.4f));
            }
        } else {
            scene.decals.push_back(decal({-2.4f, 1.6f, -3.0f}, {0, 0, 1}, 0.5f, 0.0f, 0.4f));
            scene.decals.push_back(decal({-1.2f, 1.1f, -3.0f}, {0, 0, 1}, 0.5f, 1.0f, 0.4f));
            scene.decals.push_back(decal({-0.1f, 2.0f, -3.0f}, {0, 0, 1}, 0.7f, 2.0f, 0.4f));
            scene.decals.push_back(decal({0.0f, 1.9f, -3.0f}, {0, 0, 1}, 0.45f, 0.4f,
                                         0.4f)); // overlaps the one before; this one is newer
            scene.decals.push_back(decal({1.3f, 1.4f, -3.0f}, {0, 0, 1}, 0.6f, 0.7f, 0.4f));
            RenderDecal splat = decal({1.2f, 0.0f, -1.6f}, {0, 1, 0}, 2.2f, 0.5f, 0.4f);
            splat.color[0] = 1.0f;
            splat.color[1] = 0.05f;
            splat.color[2] = 0.05f;
            splat.color[3] = 0.9f;
            scene.decals.push_back(splat);
            scene.decals.push_back(decal({-1.5f, 0.0f, -1.0f}, {0, 1, 0}, 0.6f, 0.2f, 0.4f));
            scene.decals.push_back(decal({2.6f, 1.2f, 0.1f}, {-1, 0, 0}, 0.5f, 0.0f,
                                         0.4f)); // on the pillar's side that faces the wall's left
            scene.decals.push_back(
                decal({-3.4f, 0.0f, -2.0f}, {0.0f, 0.9f, 0.436f}, 0.6f, 0.0f,
                      0.4f)); // tilted 26 degrees from the ground: the angle fade works
        }
        RenderLight sun;
        sun.type = LightType::Directional;
        sun.direction[0] = 0.5f;
        sun.direction[1] = -0.55f;
        sun.direction[2] = -0.65f;
        sun.intensity = 3.0f;
        RenderLight lamp;
        lamp.type = LightType::Point;
        lamp.position[0] = 1.0f;
        lamp.position[1] = 2.4f;
        lamp.position[2] = 0.5f;
        lamp.intensity = 20.0f;
        lamp.range = 8.0f;
        scene.lights = {sun, lamp};
        scene.camera.fovY = glm::radians(55.0f);
        scene.camera.position = {0.5f, 2.0f, 4.5f};
        scene.camera.target = {0.0f, 1.0f, -2.5f};
        scene.camera.farPlane = 60.0f;
        scene.ambient[0] = 0.04f;
        scene.ambient[1] = 0.04f;
        scene.ambient[2] = 0.05f;
        scene.ownLighting = true;
    } else if (name == "gtao") {
        // Task 11.7 (decision 098): a wide flat ground (the occlusion stays 1 there), a wall
        // meeting it in a corner, two boxes (one on the other) and a low slab on two pillars:
        // contact shadows in the corner and under the boxes, a dark gap under the slab. A weak sun
        // and a bright constant ambient, so the ambient occlusion is most of what shapes the
        // picture.
        const MeshHandle box = renderer.createMesh(makeColorCube(), "gtao_box", error);
        if (box.isNull()) {
            return false;
        }
        MaterialDesc whiteDesc;
        whiteDesc.baseColor[0] = whiteDesc.baseColor[1] = whiteDesc.baseColor[2] = 0.7f;
        whiteDesc.roughness = 0.9f;
        const MaterialHandle white = renderer.createMaterial(whiteDesc, "gtao_white", error);
        if (white.isNull()) {
            return false;
        }
        auto add = [&](const glm::vec3 &position, const glm::vec3 &size) {
            MeshDraw draw;
            draw.mesh = box;
            draw.material = white;
            const glm::mat4 model = glm::scale(glm::translate(glm::mat4(1.0f), position), size);
            std::memcpy(draw.model, &model[0][0], sizeof(draw.model));
            scene.draws.push_back(draw);
        };
        add({0.0f, -0.1f, 0.0f}, {40.0f, 0.2f, 40.0f});   // ground, top at y = 0
        add({0.0f, 1.5f, -3.2f}, {10.0f, 3.0f, 0.4f});    // wall, front face at z = -3
        add({-1.6f, 0.5f, -1.5f}, {1.0f, 1.0f, 1.0f});    // box on the ground
        add({-1.45f, 1.25f, -1.45f}, {0.5f, 0.5f, 0.5f}); // a smaller one on top of it
        add({1.4f, 0.6f, -1.0f}, {0.2f, 1.2f, 0.2f});     // pillar
        add({2.6f, 0.6f, -1.0f}, {0.2f, 1.2f, 0.2f});     // pillar
        add({2.0f, 1.3f, -1.0f}, {1.6f, 0.2f, 1.0f}); // slab on the pillars (gap of 1.2 m below)
        RenderLight sun;
        sun.type = LightType::Directional;
        sun.direction[0] = 0.3f;
        sun.direction[1] = -0.8f;
        sun.direction[2] = -0.5f;
        sun.intensity = 0.5f;
        scene.lights = {sun};
        scene.camera.fovY = glm::radians(55.0f);
        scene.camera.position = {0.0f, 2.2f, 3.8f};
        scene.camera.target = {0.0f, 0.4f, -1.5f};
        scene.camera.farPlane = 80.0f;
        scene.ambient[0] = 0.4f;
        scene.ambient[1] = 0.4f;
        scene.ambient[2] = 0.4f;
        scene.ownLighting = true;
    } else if (name == "fog") {
        // Task 11.10 (decision 106): a ground, a row of columns going away from the camera and a
        // low sun with shadows: the shadow of every column is a visible shaft in the fog. A box of
        // denser, blue-tinted fog sits on the left. The fog itself is switched on by the view (the
        // golden test sets render.fog and the density).
        const MeshHandle box = renderer.createMesh(makeColorCube(), "fog_box", error);
        if (box.isNull()) {
            return false;
        }
        MaterialDesc desc;
        desc.baseColor[0] = desc.baseColor[1] = desc.baseColor[2] = 0.7f;
        desc.roughness = 0.9f;
        const MaterialHandle white = renderer.createMaterial(desc, "fog_white", error);
        if (white.isNull()) {
            return false;
        }
        auto add = [&](const glm::vec3 &position, const glm::vec3 &size) {
            MeshDraw draw;
            draw.mesh = box;
            draw.material = white;
            const glm::mat4 model = glm::scale(glm::translate(glm::mat4(1.0f), position), size);
            std::memcpy(draw.model, &model[0][0], sizeof(draw.model));
            scene.draws.push_back(draw);
        };
        add({0.0f, -0.1f, 0.0f}, {60.0f, 0.2f, 60.0f}); // ground, top at y = 0
        for (int i = 0; i < 6; ++i) {
            const float z = -3.0f - 4.0f * static_cast<float>(i);
            add({-2.5f, 2.0f, z}, {0.8f, 4.0f, 0.8f});
            add({2.5f, 2.0f, z}, {0.8f, 4.0f, 0.8f});
        }
        RenderLight sun;
        sun.type = LightType::Directional;
        sun.direction[0] = -0.4f; // shines towards the camera: the fog in front of the columns'
                                  // shadows glows (forward scattering)
        sun.direction[1] = -0.3f;
        sun.direction[2] = 0.7f;
        sun.intensity = 3.0f;
        sun.castsShadows = true;
        scene.lights = {sun};
        RenderFogVolume volume;
        const glm::mat4 volumeModel =
            glm::scale(glm::translate(glm::mat4(1.0f), glm::vec3(-5.0f, 1.5f, -10.0f)),
                       glm::vec3(4.0f, 3.0f, 8.0f));
        std::memcpy(volume.model, &volumeModel[0][0], sizeof(volume.model));
        volume.color[0] = 0.4f;
        volume.color[1] = 0.6f;
        volume.color[2] = 1.0f;
        volume.density = 0.6f;
        volume.blendDistance = 0.5f;
        scene.fogVolumes = {volume};
        scene.camera.fovY = glm::radians(55.0f);
        scene.camera.position = {0.0f, 1.8f, 4.0f};
        scene.camera.target = {0.0f, 1.5f, -12.0f};
        scene.camera.farPlane = 80.0f;
        scene.ambient[0] = 0.1f;
        scene.ambient[1] = 0.12f;
        scene.ambient[2] = 0.15f;
        scene.ownLighting = true;
    } else if (name == "probes") {
        // Task 11.8a (decision 100): the sky alone cannot reflect the walls of the room; the probe
        // baked in the middle of it can. The camera stands in the open front of the room (inside
        // the probe's box), the spheres are on the floor in front of the orange back wall.
        const MeshHandle box = renderer.createMesh(makeColorCube(), "probes_box", error);
        const MeshHandle sphere =
            box.isNull() ? MeshHandle{}
                         : renderer.createMesh(makeUvSphere(0.7f), "probes_sphere", error);
        if (box.isNull() || sphere.isNull()) {
            return false;
        }
        auto material = [&](const char *label, float r, float g, float b, float metallic,
                            float roughness) {
            MaterialDesc desc;
            desc.baseColor[0] = r;
            desc.baseColor[1] = g;
            desc.baseColor[2] = b;
            desc.metallic = metallic;
            desc.roughness = roughness;
            return renderer.createMaterial(desc, std::string("probes_") + label, error);
        };
        const MaterialHandle floor = material("floor", 0.55f, 0.55f, 0.55f, 0.0f, 0.12f);
        const MaterialHandle orange = material("orange", 0.95f, 0.35f, 0.05f, 0.0f, 0.8f);
        const MaterialHandle blue = material("blue", 0.1f, 0.25f, 0.95f, 0.0f, 0.8f);
        const MaterialHandle chrome = material("chrome", 0.95f, 0.95f, 0.95f, 1.0f, 0.04f);
        const MaterialHandle brushed = material("brushed", 0.9f, 0.75f, 0.45f, 1.0f, 0.3f);
        const MaterialHandle glossy = material("glossy", 0.8f, 0.8f, 0.8f, 0.0f, 0.08f);
        if (floor.isNull() || orange.isNull() || blue.isNull() || chrome.isNull() ||
            brushed.isNull() || glossy.isNull()) {
            return false;
        }
        auto add = [&](MeshHandle mesh, MaterialHandle surface, const glm::vec3 &position,
                       const glm::vec3 &size) {
            MeshDraw draw;
            draw.mesh = mesh;
            draw.material = surface;
            const glm::mat4 model = glm::scale(glm::translate(glm::mat4(1.0f), position), size);
            std::memcpy(draw.model, &model[0][0], sizeof(draw.model));
            scene.draws.push_back(draw);
        };
        add(box, floor, {0.0f, -0.1f, 0.0f}, {12.0f, 0.2f, 12.0f}); // floor, top at y = 0
        add(box, orange, {0.0f, 2.0f, -5.1f},
            {12.0f, 4.0f, 0.2f});                                 // back wall, front face at z = -5
        add(box, blue, {-6.1f, 2.0f, 0.0f}, {0.2f, 4.0f, 12.0f}); // left wall, inner face at x = -6
        add(sphere, chrome, {-1.8f, 0.7f, -1.0f}, {1.0f, 1.0f, 1.0f});
        add(sphere, brushed, {0.0f, 0.7f, -2.0f}, {1.0f, 1.0f, 1.0f});
        add(sphere, glossy, {1.8f, 0.7f, -1.0f}, {1.0f, 1.0f, 1.0f});
        RenderLight sun;
        sun.type = LightType::Directional;
        sun.direction[0] = 0.3f;
        sun.direction[1] = -0.8f;
        sun.direction[2] = -0.5f;
        sun.intensity = 1.0f;
        scene.lights = {sun};
        RenderReflectionProbe probe;
        probe.id = 1;
        probe.position[0] = 0.0f;
        probe.position[1] = 1.2f;
        probe.position[2] = 0.0f;
        probe.extents[0] = 6.0f;
        probe.extents[1] = 3.0f;
        probe.extents[2] = 6.0f;
        probe.blendDistance = 1.0f;
        probe.resolution = 128;
        scene.reflectionProbes = {probe};
        scene.camera.fovY = glm::radians(55.0f);
        scene.camera.position = {0.0f, 1.7f, 4.5f};
        scene.camera.target = {0.0f, 0.8f, -2.0f};
        scene.camera.farPlane = 60.0f;
        scene.ownLighting = true;
    } else if (name == "ssr") {
        // Task 11.8b (decision 102): a dark mirror floor in front of a red box, a green box, a blue
        // sphere and a chrome sphere under the sky. The floor reflects the objects (screen-space
        // reflections, where the ray finds them) and the sky (the environment, where it misses);
        // the chrome sphere reflects the floor and the other objects. No walls and no probe: the
        // environment alone is what the rays fall back to.
        const MeshHandle box = renderer.createMesh(makeColorCube(), "ssr_box", error);
        const MeshHandle sphere =
            box.isNull() ? MeshHandle{}
                         : renderer.createMesh(makeUvSphere(0.7f), "ssr_sphere", error);
        if (box.isNull() || sphere.isNull()) {
            return false;
        }
        auto material = [&](const char *label, float r, float g, float b, float metallic,
                            float roughness) {
            MaterialDesc desc;
            desc.baseColor[0] = r;
            desc.baseColor[1] = g;
            desc.baseColor[2] = b;
            desc.metallic = metallic;
            desc.roughness = roughness;
            return renderer.createMaterial(desc, std::string("ssr_") + label, error);
        };
        const MaterialHandle mirror = material("mirror", 0.6f, 0.6f, 0.65f, 1.0f, 0.03f);
        const MaterialHandle red = material("red", 0.9f, 0.08f, 0.05f, 0.0f, 0.7f);
        const MaterialHandle green = material("green", 0.1f, 0.75f, 0.15f, 0.0f, 0.7f);
        const MaterialHandle blue = material("blue", 0.1f, 0.2f, 0.95f, 0.0f, 0.5f);
        const MaterialHandle chrome = material("chrome", 0.95f, 0.95f, 0.95f, 1.0f, 0.05f);
        if (mirror.isNull() || red.isNull() || green.isNull() || blue.isNull() || chrome.isNull()) {
            return false;
        }
        auto add = [&](MeshHandle mesh, MaterialHandle surface, const glm::vec3 &position,
                       const glm::vec3 &size) {
            MeshDraw draw;
            draw.mesh = mesh;
            draw.material = surface;
            const glm::mat4 model = glm::scale(glm::translate(glm::mat4(1.0f), position), size);
            std::memcpy(draw.model, &model[0][0], sizeof(draw.model));
            scene.draws.push_back(draw);
        };
        add(box, mirror, {0.0f, -0.1f, 0.0f}, {30.0f, 0.2f, 30.0f}); // floor, top at y = 0
        add(box, red, {-1.6f, 0.6f, -1.5f}, {1.2f, 1.2f, 1.2f});
        add(box, green, {1.7f, 0.9f, -2.5f}, {1.0f, 1.8f, 1.0f});
        add(sphere, blue, {0.0f, 0.7f, -0.2f}, {1.0f, 1.0f, 1.0f});
        add(sphere, chrome, {3.4f, 0.7f, -0.6f}, {1.0f, 1.0f, 1.0f});
        RenderLight sun;
        sun.type = LightType::Directional;
        sun.direction[0] = 0.3f;
        sun.direction[1] = -0.8f;
        sun.direction[2] = -0.5f;
        sun.intensity = 1.0f;
        scene.lights = {sun};
        scene.camera.fovY = glm::radians(55.0f);
        scene.camera.position = {0.0f, 2.0f, 5.0f};
        scene.camera.target = {0.3f, 0.5f, -1.5f};
        scene.camera.farPlane = 80.0f;
        scene.ownLighting = true;
    } else if (name == "particles" || name == "many_particles") {
        // Task 11.6 (decision 097): the decals scene's ground, wall and pillar with three effects.
        // "puff": grey alpha-blended smoke rising from the ground (soft where it meets the floor);
        // "sparks": a burst of additive streaks thrown off the wall; "flame": additive orange from
        // the pillar's top. All lifetimes are equal, so the alive count is exact. many_particles is
        // the benchmark: ten big soft puffs that fill the pool.
        const MeshHandle box = renderer.createMesh(makeColorCube(), "particles_box", error);
        if (box.isNull()) {
            return false;
        }
        MaterialDesc groundDesc;
        groundDesc.baseColor[0] = 0.55f;
        groundDesc.baseColor[1] = 0.5f;
        groundDesc.baseColor[2] = 0.42f;
        groundDesc.roughness = 0.85f;
        MaterialDesc wallDesc;
        wallDesc.baseColor[0] = 0.75f;
        wallDesc.baseColor[1] = 0.72f;
        wallDesc.baseColor[2] = 0.68f;
        wallDesc.roughness = 0.6f;
        const MaterialHandle groundMaterial =
            renderer.createMaterial(groundDesc, "particles_ground", error);
        const MaterialHandle wallMaterial =
            groundMaterial.isNull() ? MaterialHandle{}
                                    : renderer.createMaterial(wallDesc, "particles_wall", error);
        if (groundMaterial.isNull() || wallMaterial.isNull()) {
            return false;
        }
        auto add = [&](MaterialHandle material, const glm::vec3 &position, const glm::vec3 &size) {
            MeshDraw draw;
            draw.mesh = box;
            draw.material = material;
            const glm::mat4 model = glm::scale(glm::translate(glm::mat4(1.0f), position), size);
            std::memcpy(draw.model, &model[0][0], sizeof(draw.model));
            scene.draws.push_back(draw);
        };
        add(groundMaterial, {0.0f, -0.1f, 0.0f}, {20.0f, 0.2f, 20.0f});
        add(wallMaterial, {0.0f, 1.5f, -3.2f}, {8.0f, 3.0f, 0.4f});
        add(wallMaterial, {3.0f, 1.0f, 0.0f}, {0.8f, 2.0f, 0.8f});
        ParticleEffect puff;
        puff.name = "puff";
        puff.rate = 40.0f;
        puff.lifetime[0] = puff.lifetime[1] = 2.0f;
        puff.speed[0] = 0.4f;
        puff.speed[1] = 0.9f;
        puff.coneAngle = 0.35f;
        puff.radius = 0.25f;
        puff.size[0] = 0.3f;
        puff.size[1] = 1.1f;
        puff.color0[0] = puff.color0[1] = puff.color0[2] = 0.7f;
        puff.color0[3] = 0.55f;
        puff.color1[0] = puff.color1[1] = puff.color1[2] = 0.5f;
        puff.color1[3] = 0.0f;
        puff.gravity[1] = 0.15f;
        puff.drag = 0.8f;
        puff.softness = 0.4f;
        puff.spin = 0.5f;
        ParticleEffect sparks;
        sparks.name = "sparks";
        sparks.additive = true;
        sparks.burst = 120;
        sparks.lifetime[0] = sparks.lifetime[1] = 1.0f;
        sparks.speed[0] = 2.0f;
        sparks.speed[1] = 6.0f;
        sparks.coneAngle = 0.9f;
        sparks.size[0] = 0.05f;
        sparks.size[1] = 0.02f;
        sparks.color0[0] = 6.0f;
        sparks.color0[1] = 3.0f;
        sparks.color0[2] = 0.8f;
        sparks.color0[3] = 1.0f;
        sparks.color1[0] = 2.0f;
        sparks.color1[1] = 0.4f;
        sparks.color1[2] = 0.1f;
        sparks.color1[3] = 0.0f;
        sparks.drag = 0.3f;
        sparks.softness = 0.0f;
        sparks.stretch = 0.04f;
        ParticleEffect flame;
        flame.name = "flame";
        flame.additive = true;
        flame.rate = 60.0f;
        flame.lifetime[0] = flame.lifetime[1] = 0.8f;
        flame.speed[0] = 0.8f;
        flame.speed[1] = 1.4f;
        flame.coneAngle = 0.25f;
        flame.radius = 0.12f;
        flame.size[0] = 0.28f;
        flame.size[1] = 0.05f;
        flame.color0[0] = 3.0f;
        flame.color0[1] = 1.2f;
        flame.color0[2] = 0.2f;
        flame.color0[3] = 0.8f;
        flame.color1[0] = 1.0f;
        flame.color1[1] = 0.1f;
        flame.color1[2] = 0.0f;
        flame.color1[3] = 0.0f;
        flame.gravity[1] = 0.5f;
        flame.softness = 0.15f;
        scene.particleEffects = {puff, sparks, flame};
        // an emitter at `point` whose effect points along `direction`
        uint32_t nextId = 1;
        auto emitter = [&](uint32_t effect, const glm::vec3 &point, const glm::vec3 &direction) {
            const glm::vec3 up = std::abs(direction.y) > 0.9f ? glm::vec3(0.0f, 0.0f, -1.0f)
                                                              : glm::vec3(0.0f, 1.0f, 0.0f);
            const glm::vec3 x = glm::normalize(glm::cross(up, direction));
            const glm::vec3 y = glm::cross(direction, x);
            const glm::mat4 model(glm::vec4(x, 0.0f), glm::vec4(y, 0.0f),
                                  glm::vec4(direction, 0.0f), glm::vec4(point, 1.0f));
            RenderParticleEmitter out;
            out.id = nextId++;
            out.effect = effect;
            std::memcpy(out.model, &model[0][0], sizeof(out.model));
            scene.particles.push_back(out);
        };
        if (name == "many_particles") {
            scene.particleEffects[0].rate = 800.0f;
            scene.particleEffects[0].size[0] = 0.5f;
            scene.particleEffects[0].size[1] = 1.4f;
            for (int i = 0; i < 10; ++i) {
                emitter(0,
                        {-4.5f + 1.0f * static_cast<float>(i), 0.0f,
                         -0.5f + 0.3f * static_cast<float>(i % 3)},
                        {0.0f, 1.0f, 0.0f});
            }
        } else {
            emitter(0, {-1.8f, 0.0f, -0.5f}, {0.0f, 1.0f, 0.0f});
            emitter(1, {0.6f, 1.6f, -2.98f}, {0.0f, 0.0f, 1.0f});
            emitter(2, {3.0f, 2.0f, 0.0f}, {0.0f, 1.0f, 0.0f});
        }
        RenderLight sun;
        sun.type = LightType::Directional;
        sun.direction[0] = 0.5f;
        sun.direction[1] = -0.55f;
        sun.direction[2] = -0.65f;
        sun.intensity = 3.0f;
        scene.lights = {sun};
        scene.camera.fovY = glm::radians(55.0f);
        scene.camera.position = {0.5f, 1.8f, 5.0f};
        scene.camera.target = {0.0f, 1.0f, -2.5f};
        scene.camera.farPlane = 60.0f;
        scene.ambient[0] = 0.05f;
        scene.ambient[1] = 0.05f;
        scene.ambient[2] = 0.06f;
        scene.ownLighting = true;
        renderer.setParticleEffects(scene.particleEffects);
    } else if (name == "skinned") {
        // Task 7.8c: one skinned column (3 joints, 13 rings, tent weights) drawn twice from the
        // same mesh: straight (identity palette) on the left and bent (hand-computed palette) on
        // the right. Two palettes, so two deformed copies of the mesh.
        constexpr uint32_t SEGMENTS = 16, RINGS = 12;
        constexpr float HEIGHT = 3.0f, RADIUS = 0.25f, PI = 3.14159265f;
        MeshData column;
        for (uint32_t ring = 0; ring <= RINGS; ++ring) {
            const float y = HEIGHT * static_cast<float>(ring) / static_cast<float>(RINGS);
            const float t = y / (0.5f * HEIGHT); // 0 at joint 0, 1 at joint 1, 2 at joint 2
            MeshSkinVertex skin{};
            skin.joints[0] = static_cast<uint16_t>(t < 1.0f ? 0 : 1);
            skin.joints[1] = static_cast<uint16_t>(t < 1.0f ? 1 : 2);
            const float f = t < 1.0f ? t : t - 1.0f;
            skin.weights[0] = 1.0f - f;
            skin.weights[1] = f;
            for (uint32_t segment = 0; segment <= SEGMENTS; ++segment) {
                const float phi =
                    2.0f * PI * static_cast<float>(segment) / static_cast<float>(SEGMENTS);
                MeshVertex vertex{};
                vertex.position[0] = RADIUS * std::cos(phi);
                vertex.position[1] = y;
                vertex.position[2] = RADIUS * std::sin(phi);
                vertex.normal[0] = std::cos(phi);
                vertex.normal[2] = std::sin(phi);
                vertex.uv[0] = static_cast<float>(segment) / static_cast<float>(SEGMENTS);
                vertex.uv[1] = static_cast<float>(ring) / static_cast<float>(RINGS);
                vertex.tangent[0] = -std::sin(phi);
                vertex.tangent[2] = std::cos(phi);
                vertex.tangent[3] = 1.0f;
                column.vertices.push_back(vertex);
                column.skin.push_back(skin);
            }
        }
        for (uint32_t ring = 0; ring < RINGS; ++ring) {
            for (uint32_t segment = 0; segment < SEGMENTS; ++segment) {
                const uint32_t a = ring * (SEGMENTS + 1) + segment, b = a + SEGMENTS + 1;
                for (const uint32_t index : {a, a + 1, b, a + 1, b + 1, b}) {
                    column.indices.push_back(index);
                }
            }
        }
        const MeshHandle mesh = renderer.createMesh(column, "skinned_column", error);
        MaterialDesc desc;
        desc.baseColor[0] = 0.85f;
        desc.baseColor[1] = 0.4f;
        desc.baseColor[2] = 0.2f;
        desc.roughness = 0.5f;
        const MaterialHandle material =
            mesh.isNull() ? MaterialHandle{}
                          : renderer.createMaterial(desc, "skinned_column", error);
        if (mesh.isNull() || material.isNull()) {
            return false;
        }
        // joints at y = 0, 1.5 and 3 (bind pose: translations); the bent pose turns joint 1 by 30
        // degrees and joint 2 by 30 more about Z, each about its own origin. skin matrix = joint's
        // world matrix * inverse bind.
        static float straight[3][16], bent[3][16];
        const glm::mat4 up = glm::translate(glm::mat4(1.0f), glm::vec3(0.0f, 1.5f, 0.0f));
        const glm::mat4 turn =
            glm::rotate(glm::mat4(1.0f), glm::radians(30.0f), glm::vec3(0, 0, 1));
        const glm::mat4 world1 = up * turn;
        const glm::mat4 world2 = world1 * up * turn;
        const glm::mat4 identity(1.0f);
        const glm::mat4 skins[3] = {glm::mat4(1.0f), world1 * glm::inverse(up),
                                    world2 * glm::inverse(up * up)};
        for (int j = 0; j < 3; ++j) {
            std::memcpy(straight[j], &identity[0][0], sizeof(straight[j]));
            std::memcpy(bent[j], &skins[j][0][0], sizeof(bent[j]));
        }
        for (int i = 0; i < 2; ++i) {
            MeshDraw draw;
            draw.mesh = mesh;
            draw.material = material;
            draw.flags = DRAW_CASTS_SHADOW;
            const glm::mat4 model =
                glm::translate(glm::mat4(1.0f), glm::vec3(i == 0 ? -1.2f : 0.6f, 0.0f, 0.0f));
            std::memcpy(draw.model, &model[0][0], sizeof(draw.model));
            draw.skinMatrices = i == 0 ? straight[0] : bent[0];
            draw.skinJointCount = 3;
            scene.draws.push_back(draw);
        }
        MeshHandle ground = renderer.createMesh(makeColorCube(), "skinned_ground", error);
        if (ground.isNull()) {
            return false;
        }
        MaterialDesc groundDesc;
        groundDesc.baseColor[0] = groundDesc.baseColor[1] = groundDesc.baseColor[2] = 0.55f;
        groundDesc.roughness = 0.9f;
        MeshDraw floor;
        floor.mesh = ground;
        floor.material = renderer.createMaterial(groundDesc, "skinned_ground", error);
        floor.flags = DRAW_CASTS_SHADOW;
        const glm::mat4 floorModel =
            glm::scale(glm::translate(glm::mat4(1.0f), glm::vec3(0.0f, -0.1f, 0.0f)),
                       glm::vec3(12.0f, 0.2f, 8.0f));
        std::memcpy(floor.model, &floorModel[0][0], sizeof(floor.model));
        scene.draws.push_back(floor);
        scene.camera.fovY = glm::radians(45.0f);
        scene.camera.position = {0.0f, 1.8f, 8.0f};
        scene.camera.target = {0.0f, 1.5f, 0.0f};
        RenderLight sun;
        sun.type = LightType::Directional;
        sun.intensity = 3.0f;
        sun.castsShadows = true;
        sun.direction[0] = 0.5f;
        sun.direction[1] = -0.7f;
        sun.direction[2] = -0.5f;
        scene.lights = {sun};
        scene.ambient[0] = 0.05f;
        scene.ambient[1] = 0.05f;
        scene.ambient[2] = 0.06f;
        scene.ownLighting = true;
    } else if (name == "viewmodel" || name == "hidden_owner") {
        const bool arms = name == "viewmodel";
        const MeshHandle box = renderer.createMesh(makeColorCube(), "owner_box", error);
        const MeshHandle sphere =
            box.isNull() ? MeshHandle{}
                         : renderer.createMesh(makeUvSphere(0.5f), "owner_sphere", error);
        if (box.isNull() || sphere.isNull()) {
            return false;
        }
        MaterialDesc wallDesc;
        wallDesc.baseColor[0] = wallDesc.baseColor[1] = wallDesc.baseColor[2] = 0.6f;
        wallDesc.roughness = 0.9f;
        MaterialDesc objectDesc;
        objectDesc.baseColor[0] = 0.85f;
        objectDesc.baseColor[1] = 0.4f;
        objectDesc.baseColor[2] = 0.2f;
        objectDesc.roughness = 0.6f;
        const MaterialHandle wallMaterial = renderer.createMaterial(wallDesc, "owner_wall", error);
        const MaterialHandle objectMaterial =
            wallMaterial.isNull() ? MaterialHandle{}
                                  : renderer.createMaterial(objectDesc, "owner_object", error);
        if (wallMaterial.isNull() || objectMaterial.isNull()) {
            return false;
        }
        auto add = [&](MeshHandle mesh, MaterialHandle material, const glm::vec3 &position,
                       const glm::vec3 &size, uint32_t flags) {
            MeshDraw draw;
            draw.mesh = mesh;
            draw.material = material;
            draw.flags = flags;
            draw.owner = flags & (DRAW_OWNER_ONLY | DRAW_HIDDEN_FROM_OWNER) ? 1u : 0u;
            const glm::mat4 model = glm::scale(glm::translate(glm::mat4(1.0f), position), size);
            std::memcpy(draw.model, &model[0][0], sizeof(draw.model));
            scene.draws.push_back(draw);
        };
        scene.owner = 1;
        RenderLight sun;
        sun.type = LightType::Directional;
        sun.intensity = 3.0f;
        sun.castsShadows = true;
        if (arms) {
            // a wall right in front of the camera and an arm-like bar that reaches through it: in
            // the world the tip is inside and behind the wall, so only the view-model pass (own
            // field of view, depth range in front of everything) keeps the bar whole
            add(box, wallMaterial, {0.0f, 1.5f, 3.6f}, {8.0f, 5.0f, 0.2f}, DRAW_CASTS_SHADOW);
            add(box, objectMaterial, {0.45f, 1.1f, 3.9f}, {0.25f, 0.25f, 2.0f}, DRAW_OWNER_ONLY);
            scene.camera.fovY = glm::radians(60.0f);
            scene.camera.position = {0.0f, 1.5f, 5.0f};
            scene.camera.target = {0.0f, 1.5f, 0.0f};
            scene.viewModelFovY = glm::radians(75.0f);
            sun.direction[0] = 0.3f;
            sun.direction[1] = -0.5f;
            sun.direction[2] = -0.8f;
        } else {
            // the player's own body (hidden from the owner) stands in front of the camera and still
            // throws its shadow on the ground
            add(box, wallMaterial, {0.0f, -0.1f, 0.0f}, {20.0f, 0.2f, 20.0f}, DRAW_CASTS_SHADOW);
            add(box, objectMaterial, {0.0f, 1.0f, 2.0f}, {1.0f, 2.0f, 1.0f},
                DRAW_HIDDEN_FROM_OWNER | DRAW_CASTS_SHADOW);
            add(sphere, objectMaterial, {-2.5f, 0.5f, 0.0f}, {1.0f, 1.0f, 1.0f}, DRAW_CASTS_SHADOW);
            scene.camera.fovY = glm::radians(55.0f);
            scene.camera.position = {0.0f, 3.0f, 6.0f};
            scene.camera.target = {0.0f, 0.5f, 0.0f};
            sun.direction[0] = 0.7f;
            sun.direction[1] = -0.6f;
            sun.direction[2] = -0.35f;
        }
        scene.lights = {sun};
        scene.ambient[0] = 0.05f;
        scene.ambient[1] = 0.05f;
        scene.ambient[2] = 0.06f;
        scene.ownLighting = true;
    } else {
        if (error != nullptr) {
            *error = std::format("unknown test scene '{}'", name);
        }
        return false;
    }
    *out = std::move(scene);
    return true;
}

} // namespace stok
