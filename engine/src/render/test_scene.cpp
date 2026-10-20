// Hand-made test geometry and camera (see stok/render/test_scene.hpp).
#include "stok/render/test_scene.hpp"

#include <cmath>

namespace stok {

MeshData makeColorCube(float halfSize) {
    struct Face {
        float normal[3];
        float u[3];
        float v[3]; // u x v = normal, so the corners below go counter-clockwise seen from outside
        float color[3];
    };
    static const Face FACES[6] = {
        {{1, 0, 0}, {0, 1, 0}, {0, 0, 1}, {1, 0, 0}},  {{-1, 0, 0}, {0, 0, 1}, {0, 1, 0}, {0, 1, 1}},
        {{0, 1, 0}, {0, 0, 1}, {1, 0, 0}, {0, 1, 0}},  {{0, -1, 0}, {1, 0, 0}, {0, 0, 1}, {1, 0, 1}},
        {{0, 0, 1}, {1, 0, 0}, {0, 1, 0}, {0, 0, 1}},  {{0, 0, -1}, {0, 1, 0}, {1, 0, 0}, {1, 1, 0}},
    };
    static const float CORNERS[4][2] = {{-1, -1}, {1, -1}, {1, 1}, {-1, 1}};

    MeshData mesh;
    for (const Face &face : FACES) {
        const uint32_t first = static_cast<uint32_t>(mesh.vertices.size());
        for (const auto &corner : CORNERS) {
            MeshVertex vertex{};
            for (int axis = 0; axis < 3; ++axis) {
                vertex.position[axis] = halfSize * (face.normal[axis] + corner[0] * face.u[axis] + corner[1] * face.v[axis]);
                vertex.color[axis] = face.color[axis];
            }
            mesh.vertices.push_back(vertex);
        }
        for (const uint32_t offset : {0u, 1u, 2u, 0u, 2u, 3u}) {
            mesh.indices.push_back(first + offset);
        }
    }
    return mesh;
}

void makeTestCubeViewProjection(float aspect, float out[16]) {
    // view = rotate about Y by -45 degrees, then about X by 35.264 degrees (the isometric angle), then the camera looks down -Z
    constexpr float PI = 3.14159265358979f;
    const float yaw = -45.0f * PI / 180.0f;
    const float pitch = std::atan(1.0f / std::sqrt(2.0f));
    const float cy = std::cos(yaw), sy = std::sin(yaw), cp = std::cos(pitch), sp = std::sin(pitch);
    // rows of R = Rx(pitch) * Ry(yaw); a point p goes to R * p (x right, y up, z towards the viewer)
    const float r[3][3] = {{cy, 0, sy}, {sp * sy, cp, -sp * cy}, {-cp * sy, sp, cp * cy}};
    const float scale = 1.0f;
    // orthographic: x / aspect, y flipped for Vulkan, depth 0.5 - z * 0.25 (nearer is smaller; it stays inside 0..1)
    const float rows[4][3] = {
        {scale * r[0][0] / aspect, scale * r[0][1] / aspect, scale * r[0][2] / aspect},
        {-scale * r[1][0], -scale * r[1][1], -scale * r[1][2]},
        {-0.25f * r[2][0], -0.25f * r[2][1], -0.25f * r[2][2]},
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

} // namespace stok
