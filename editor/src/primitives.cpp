#include "primitives.hpp"

#include "stok/core/log.hpp"
#include "stok/core/profile.hpp"

#include <cmath>
#include <cstdint>
#include <cstring>
#include <fstream>
#include <system_error>
#include <vector>

namespace stok::editor {

namespace {

constexpr const char *CUBE_GUID = "5701b0b0c0de4a11a0000000000c0be1";
constexpr const char *PLANE_GUID = "5701b0b0c0de4a11a0000000000a1a4e";
constexpr const char *SPHERE_GUID = "5701b0b0c0de4a11a00000000005f3e5";

struct MeshData {
    std::vector<float> positions;
    std::vector<float> normals;
    std::vector<float> uvs;
    std::vector<uint16_t> indices;
};

MeshData cubeData() {
    MeshData m;
    struct Face {
        float n[3];
        float u[3]; // direction of the texture u axis
        float v[3]; // direction of the texture v axis
    };
    const Face faces[6] = {
        {{1, 0, 0}, {0, 0, -1}, {0, 1, 0}}, {{-1, 0, 0}, {0, 0, 1}, {0, 1, 0}},
        {{0, 1, 0}, {1, 0, 0}, {0, 0, -1}}, {{0, -1, 0}, {1, 0, 0}, {0, 0, 1}},
        {{0, 0, 1}, {1, 0, 0}, {0, 1, 0}},  {{0, 0, -1}, {-1, 0, 0}, {0, 1, 0}},
    };
    const float corners[4][2] = {{-1, -1}, {1, -1}, {1, 1}, {-1, 1}};
    for (int f = 0; f < 6; ++f) {
        const uint16_t base = static_cast<uint16_t>(m.positions.size() / 3);
        for (const auto &c : corners) {
            for (int a = 0; a < 3; ++a) {
                m.positions.push_back(
                    0.5f * (faces[f].n[a] + c[0] * faces[f].u[a] + c[1] * faces[f].v[a]));
                m.normals.push_back(faces[f].n[a]);
            }
            m.uvs.push_back(c[0] * 0.5f + 0.5f);
            m.uvs.push_back(0.5f - c[1] * 0.5f);
        }
        // counter-clockwise seen from outside: u x v must equal n (checked below by choosing the
        // order)
        const float *u = faces[f].u;
        const float *v = faces[f].v;
        const float *n = faces[f].n;
        const float cx = u[1] * v[2] - u[2] * v[1];
        const float cy = u[2] * v[0] - u[0] * v[2];
        const float cz = u[0] * v[1] - u[1] * v[0];
        const bool ccw = cx * n[0] + cy * n[1] + cz * n[2] > 0.0f;
        const uint16_t order[6] = {0, 1, 2, 0, 2, 3};
        const uint16_t flipped[6] = {0, 2, 1, 0, 3, 2};
        for (int i = 0; i < 6; ++i) {
            m.indices.push_back(static_cast<uint16_t>(base + (ccw ? order[i] : flipped[i])));
        }
    }
    return m;
}

// A UV sphere of radius 0.5: 24 segments around Y, 16 rings from the top pole to the bottom pole.
MeshData sphereData() {
    MeshData m;
    constexpr int SEGMENTS = 24;
    constexpr int RINGS = 16;
    constexpr float PI = 3.14159265358979f;
    for (int ring = 0; ring <= RINGS; ++ring) {
        const float v = static_cast<float>(ring) / RINGS;
        const float polar = v * PI;
        for (int seg = 0; seg <= SEGMENTS; ++seg) {
            const float u = static_cast<float>(seg) / SEGMENTS;
            const float azimuth = u * 2.0f * PI;
            const float n[3] = {std::sin(polar) * std::cos(azimuth), std::cos(polar), std::sin(polar) * std::sin(azimuth)};
            for (int a = 0; a < 3; ++a) {
                m.positions.push_back(0.5f * n[a]);
                m.normals.push_back(n[a]);
            }
            m.uvs.push_back(u);
            m.uvs.push_back(v);
        }
    }
    const int stride = SEGMENTS + 1;
    for (int ring = 0; ring < RINGS; ++ring) {
        for (int seg = 0; seg < SEGMENTS; ++seg) {
            const uint16_t a = static_cast<uint16_t>(ring * stride + seg);
            const uint16_t b = static_cast<uint16_t>(a + stride);
            // counter-clockwise seen from outside
            m.indices.insert(m.indices.end(), {a, static_cast<uint16_t>(a + 1), b, static_cast<uint16_t>(a + 1), static_cast<uint16_t>(b + 1), b});
        }
    }
    return m;
}

MeshData planeData() {
    MeshData m;
    const float xs[4] = {-0.5f, 0.5f, 0.5f, -0.5f};
    const float zs[4] = {0.5f, 0.5f, -0.5f, -0.5f};
    const float us[4] = {0, 1, 1, 0};
    const float vs[4] = {1, 1, 0, 0};
    for (int i = 0; i < 4; ++i) {
        m.positions.insert(m.positions.end(), {xs[i], 0.0f, zs[i]});
        m.normals.insert(m.normals.end(), {0.0f, 1.0f, 0.0f});
        m.uvs.insert(m.uvs.end(), {us[i], vs[i]});
    }
    m.indices = {0, 1, 2, 0, 2, 3}; // (-x,+z) (+x,+z) (+x,-z): counter-clockwise seen from +Y
    return m;
}

void appendBytes(std::string &out, const void *data, size_t size) {
    out.append(static_cast<const char *>(data), size);
}

void put32(std::string &out, uint32_t value) {
    appendBytes(out, &value, 4); // little endian on every platform the editor runs on
}

} // namespace

const char *primitiveName(PrimitiveKind kind) {
    return kind == PrimitiveKind::Cube ? "Cube" : kind == PrimitiveKind::Sphere ? "Sphere" : "Plane";
}

Guid primitiveGuid(PrimitiveKind kind) {
    return *Guid::parse(kind == PrimitiveKind::Cube ? CUBE_GUID : kind == PrimitiveKind::Sphere ? SPHERE_GUID : PLANE_GUID);
}

std::string primitiveSourcePath(PrimitiveKind kind) {
    return kind == PrimitiveKind::Cube     ? "assets/primitives/cube.glb"
           : kind == PrimitiveKind::Sphere ? "assets/primitives/sphere.glb"
                                           : "assets/primitives/plane.glb";
}

std::string buildPrimitiveGlb(PrimitiveKind kind) {
    const MeshData m = kind == PrimitiveKind::Cube ? cubeData() : kind == PrimitiveKind::Sphere ? sphereData() : planeData();
    const size_t posBytes = m.positions.size() * 4;
    const size_t nrmBytes = m.normals.size() * 4;
    const size_t uvBytes = m.uvs.size() * 4;
    const size_t idxBytes = m.indices.size() * 2;
    std::string bin;
    appendBytes(bin, m.positions.data(), posBytes);
    appendBytes(bin, m.normals.data(), nrmBytes);
    appendBytes(bin, m.uvs.data(), uvBytes);
    appendBytes(bin, m.indices.data(), idxBytes);
    while (bin.size() % 4 != 0) {
        bin.push_back('\0');
    }
    const size_t vertexCount = m.positions.size() / 3;
    const float h = 0.5f;
    const char *minMax = kind != PrimitiveKind::Plane
                             ? "\"min\":[-0.5,-0.5,-0.5],\"max\":[0.5,0.5,0.5]"
                             : "\"min\":[-0.5,0,-0.5],\"max\":[0.5,0,0.5]";
    (void)h;
    std::string json =
        "{\"asset\":{\"version\":\"2.0\",\"generator\":\"Stokbrot editor primitives\"},"
        "\"scene\":0,\"scenes\":[{\"nodes\":[0]}],\"nodes\":[{\"mesh\":0,\"name\":\"";
    json += primitiveName(kind);
    json += "\"}],\"meshes\":[{\"name\":\"";
    json += primitiveName(kind);
    json += "\",\"primitives\":[{\"attributes\":{\"POSITION\":0,\"NORMAL\":1,\"TEXCOORD_0\":2},"
            "\"indices\":3,\"material\":0}]}],"
            "\"materials\":[{\"name\":\"Default\",\"pbrMetallicRoughness\":{\"baseColorFactor\":[0."
            "8,0.8,0.8,1],\"metallicFactor\":0,\"roughnessFactor\":0.8}}],";
    json += "\"buffers\":[{\"byteLength\":" + std::to_string(bin.size()) + "}],";
    json += "\"bufferViews\":[{\"buffer\":0,\"byteOffset\":0,\"byteLength\":" +
            std::to_string(posBytes) + ",\"target\":34962},";
    json += "{\"buffer\":0,\"byteOffset\":" + std::to_string(posBytes) +
            ",\"byteLength\":" + std::to_string(nrmBytes) + ",\"target\":34962},";
    json += "{\"buffer\":0,\"byteOffset\":" + std::to_string(posBytes + nrmBytes) +
            ",\"byteLength\":" + std::to_string(uvBytes) + ",\"target\":34962},";
    json += "{\"buffer\":0,\"byteOffset\":" + std::to_string(posBytes + nrmBytes + uvBytes) +
            ",\"byteLength\":" + std::to_string(idxBytes) + ",\"target\":34963}],";
    json += "\"accessors\":[{\"bufferView\":0,\"componentType\":5126,\"count\":" +
            std::to_string(vertexCount) + ",\"type\":\"VEC3\"," + minMax + "},";
    json += "{\"bufferView\":1,\"componentType\":5126,\"count\":" + std::to_string(vertexCount) +
            ",\"type\":\"VEC3\"},";
    json += "{\"bufferView\":2,\"componentType\":5126,\"count\":" + std::to_string(vertexCount) +
            ",\"type\":\"VEC2\"},";
    json +=
        "{\"bufferView\":3,\"componentType\":5123,\"count\":" + std::to_string(m.indices.size()) +
        ",\"type\":\"SCALAR\"}]}";
    while (json.size() % 4 != 0) {
        json.push_back(' ');
    }

    std::string glb;
    put32(glb, 0x46546C67u); // "glTF"
    put32(glb, 2u);
    put32(glb, static_cast<uint32_t>(12 + 8 + json.size() + 8 + bin.size()));
    put32(glb, static_cast<uint32_t>(json.size()));
    put32(glb, 0x4E4F534Au); // "JSON"
    glb += json;
    put32(glb, static_cast<uint32_t>(bin.size()));
    put32(glb, 0x004E4942u); // "BIN\0"
    glb += bin;
    return glb;
}

std::string buildPrimitiveMeta(PrimitiveKind kind) {
    return "{ \"guid\": \"" + primitiveGuid(kind).toString() +
           "\", \"importer\": \"model\", \"metaVersion\": 1, \"settings\": {} }\n";
}

bool ensurePrimitiveAssets(const std::filesystem::path &projectRoot, PrimitiveKind kind,
                           std::string *error, bool *written) {
    STOK_PROFILE_ZONE("primitive assets");
    if (written) {
        *written = false;
    }
    namespace fs = std::filesystem;
    const fs::path glb = projectRoot / primitiveSourcePath(kind);
    const fs::path meta = glb.string() + ".meta";
    std::error_code ec;
    if (fs::exists(glb, ec) && fs::exists(meta, ec)) {
        return true;
    }
    fs::create_directories(glb.parent_path(), ec);
    if (ec) {
        if (error) {
            *error = "cannot create " + glb.parent_path().string() + ": " + ec.message();
        }
        return false;
    }
    const auto write = [&](const fs::path &path, const std::string &bytes) {
        std::ofstream file(path, std::ios::binary | std::ios::trunc);
        file.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
        return static_cast<bool>(file);
    };
    if (!write(glb, buildPrimitiveGlb(kind)) || !write(meta, buildPrimitiveMeta(kind))) {
        if (error) {
            *error = "cannot write " + glb.string();
        }
        return false;
    }
    if (written) {
        *written = true;
    }
    return true;
}

} // namespace stok::editor
