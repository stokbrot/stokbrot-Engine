#include "stok/render/shadow_atlas.hpp"

#include <glm/glm.hpp>
#include <glm/gtc/matrix_transform.hpp>
#include <glm/gtc/type_ptr.hpp>

#include <algorithm>
#include <cmath>
#include <format>
#include <numeric>

namespace stok {

namespace {

bool fail(std::string *error, std::string message) {
    if (error != nullptr) {
        *error = std::move(message);
    }
    return false;
}

float farPlane(const AtlasLightInput &light) {
    return light.range > ATLAS_NEAR_PLANE * 2.0f ? light.range : ATLAS_DEFAULT_RANGE;
}

glm::mat4 faceMatrix(const glm::vec3 &position, const glm::vec3 &forward, const glm::vec3 &up, float fovRadians, float far) {
    const glm::mat4 view = glm::lookAtRH(position, position + forward, up);
    return glm::perspectiveRH_ZO(fovRadians, 1.0f, ATLAS_NEAR_PLANE, far) * view;
}

} // namespace

float atlasPriority(const AtlasLightInput &light, const float cameraPosition[3]) {
    const glm::vec3 offset = glm::make_vec3(light.position) - glm::make_vec3(cameraPosition);
    const float distance = std::max(glm::length(offset), 0.1f);
    return farPlane(light) / distance;
}

bool planShadowAtlas(const AtlasPlanInput &input, AtlasPlan *out, std::string *error) {
    if (input.tilesPerRow == 0 || input.tilesPerRow > 64) {
        return fail(error, std::format("shadow atlas: {} tiles per row is outside 1..64", input.tilesPerRow));
    }
    const uint32_t capacity = std::min({input.budget, input.tilesPerRow * input.tilesPerRow, MAX_ATLAS_TILES});
    out->tiles.clear();
    out->lights.assign(input.lights.size(), {});
    out->dropped = 0;

    std::vector<size_t> order(input.lights.size());
    std::iota(order.begin(), order.end(), size_t{0});
    std::vector<float> priority(input.lights.size());
    for (size_t i = 0; i < input.lights.size(); ++i) {
        const AtlasLightInput &light = input.lights[i];
        if (!light.point) {
            const glm::vec3 direction = glm::make_vec3(light.direction);
            if (!(glm::dot(direction, direction) > 1e-12f)) {
                return fail(error, std::format("shadow atlas: spot light {} has a zero direction", i));
            }
        }
        priority[i] = atlasPriority(light, input.cameraPosition);
    }
    std::stable_sort(order.begin(), order.end(), [&](size_t a, size_t b) { return priority[a] > priority[b]; });

    uint32_t used = 0;
    for (const size_t index : order) {
        const AtlasLightInput &light = input.lights[index];
        const uint32_t needed = light.point ? POINT_LIGHT_FACES : 1;
        if (used + needed > capacity) {
            ++out->dropped;
            continue;
        }
        out->lights[index] = {static_cast<uint32_t>(out->tiles.size()), needed};
        const glm::vec3 position = glm::make_vec3(light.position);
        const float far = farPlane(light);
        for (uint32_t face = 0; face < needed; ++face) {
            AtlasTile tile;
            tile.light = static_cast<uint32_t>(index);
            tile.face = face;
            tile.x = used % input.tilesPerRow;
            tile.y = used / input.tilesPerRow;
            glm::mat4 matrix;
            if (light.point) {
                static const glm::vec3 FORWARD[POINT_LIGHT_FACES] = {{1, 0, 0}, {-1, 0, 0}, {0, 1, 0}, {0, -1, 0}, {0, 0, 1}, {0, 0, -1}};
                static const glm::vec3 UP[POINT_LIGHT_FACES] = {{0, 1, 0}, {0, 1, 0}, {0, 0, 1}, {0, 0, -1}, {0, 1, 0}, {0, 1, 0}};
                matrix = faceMatrix(position, FORWARD[face], UP[face], glm::radians(90.0f), far);
            } else {
                const glm::vec3 forward = glm::normalize(glm::make_vec3(light.direction));
                const glm::vec3 up = std::abs(forward.y) > 0.99f ? glm::vec3(0, 0, 1) : glm::vec3(0, 1, 0);
                // a little wider than the cone so the PCF at the rim has texels to read
                const float fov = glm::radians(std::clamp(2.0f * light.outerConeDegrees + 4.0f, 10.0f, 170.0f));
                matrix = faceMatrix(position, forward, up, fov, far);
            }
            std::copy(glm::value_ptr(matrix), glm::value_ptr(matrix) + 16, tile.viewProjection);
            out->tiles.push_back(tile);
            ++used;
        }
    }
    return true;
}

} // namespace stok
