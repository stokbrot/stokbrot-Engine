#include "stok/render/color_grading.hpp"

#include "stok/core/profile.hpp"

#include <algorithm>
#include <charconv>
#include <cmath>
#include <format>

namespace stok {

namespace {

bool fail(std::string *error, std::string message) {
    if (error != nullptr) {
        *error = std::move(message);
    }
    return false;
}

std::string_view trim(std::string_view s) {
    while (!s.empty() && (s.front() == ' ' || s.front() == '\t' || s.front() == '\r')) {
        s.remove_prefix(1);
    }
    while (!s.empty() && (s.back() == ' ' || s.back() == '\t' || s.back() == '\r')) {
        s.remove_suffix(1);
    }
    return s;
}

bool parseFloats(std::string_view s, float *out, int count) {
    for (int i = 0; i < count; ++i) {
        s = trim(s);
        if (s.empty()) {
            return false;
        }
        const char *begin = s.data();
        const auto [end, ec] = std::from_chars(begin, begin + s.size(), out[i]);
        if (ec != std::errc() || end == begin) {
            return false;
        }
        s.remove_prefix(static_cast<size_t>(end - begin));
    }
    return trim(s).empty();
}

glm::vec3 lutTexel(const GradingLut &lut, uint32_t r, uint32_t g, uint32_t b) {
    const size_t i = ((static_cast<size_t>(b) * lut.size + g) * lut.size + r) * 3;
    return {lut.rgb[i], lut.rgb[i + 1], lut.rgb[i + 2]};
}

glm::vec3 sampleLut(const GradingLut &lut, glm::vec3 c) {
    const float last = static_cast<float>(lut.size - 1);
    const glm::vec3 p = glm::clamp(c, 0.0f, 1.0f) * last;
    const glm::uvec3 i0 = glm::min(glm::uvec3(p), glm::uvec3(lut.size - 1));
    const glm::uvec3 i1 = glm::min(i0 + 1u, glm::uvec3(lut.size - 1));
    const glm::vec3 f = p - glm::vec3(i0);
    const auto row = [&](uint32_t g, uint32_t b) { return glm::mix(lutTexel(lut, i0.x, g, b), lutTexel(lut, i1.x, g, b), f.x); };
    const auto plane = [&](uint32_t b) { return glm::mix(row(i0.y, b), row(i1.y, b), f.y); };
    return glm::mix(plane(i0.z), plane(i1.z), f.z);
}

float srgbEncode(float c) { return c <= 0.0031308f ? c * 12.92f : 1.055f * std::pow(c, 1.0f / 2.4f) - 0.055f; }
float srgbDecode(float c) { return c <= 0.04045f ? c / 12.92f : std::pow((c + 0.055f) / 1.055f, 2.4f); }

} // namespace

std::shared_ptr<const GradingLut> identityGradingLut() {
    static const std::shared_ptr<const GradingLut> lut = [] {
        auto identity = std::make_shared<GradingLut>();
        const uint32_t n = GRADING_LUT_SIZE;
        identity->rgb.reserve(static_cast<size_t>(n) * n * n * 3);
        for (uint32_t b = 0; b < n; ++b) {
            for (uint32_t g = 0; g < n; ++g) {
                for (uint32_t r = 0; r < n; ++r) {
                    identity->rgb.push_back(static_cast<float>(r) / static_cast<float>(n - 1));
                    identity->rgb.push_back(static_cast<float>(g) / static_cast<float>(n - 1));
                    identity->rgb.push_back(static_cast<float>(b) / static_cast<float>(n - 1));
                }
            }
        }
        return identity;
    }();
    return lut;
}

bool parseCubeLut(std::string_view text, GradingLut *out, std::string *error) {
    STOK_PROFILE_ZONE("parseCubeLut");
    uint32_t size = 0;
    float domainMin[3] = {0, 0, 0};
    float domainMax[3] = {1, 1, 1};
    std::vector<float> data;
    size_t lineNumber = 0;
    while (!text.empty()) {
        const size_t newline = text.find('\n');
        const std::string_view line = trim(text.substr(0, newline));
        text = newline == std::string_view::npos ? std::string_view() : text.substr(newline + 1);
        ++lineNumber;
        if (line.empty() || line.front() == '#' || line.starts_with("TITLE")) {
            continue;
        }
        const auto bad = [&](const char *what) { return fail(error, std::format("line {}: {}", lineNumber, what)); };
        if (line.starts_with("LUT_1D_SIZE")) {
            return bad("1D LUTs are not supported (use LUT_3D_SIZE)");
        }
        if (line.starts_with("LUT_3D_SIZE")) {
            float value = 0.0f;
            if (!parseFloats(line.substr(11), &value, 1) || value < 2.0f || value > 256.0f || value != std::floor(value)) {
                return bad("LUT_3D_SIZE must be an integer from 2 to 256");
            }
            size = static_cast<uint32_t>(value);
            data.reserve(static_cast<size_t>(size) * size * size * 3);
            continue;
        }
        if (line.starts_with("DOMAIN_MIN")) {
            if (!parseFloats(line.substr(10), domainMin, 3)) {
                return bad("DOMAIN_MIN needs three numbers");
            }
            continue;
        }
        if (line.starts_with("DOMAIN_MAX")) {
            if (!parseFloats(line.substr(10), domainMax, 3)) {
                return bad("DOMAIN_MAX needs three numbers");
            }
            continue;
        }
        if (size == 0) {
            return bad("a data line before LUT_3D_SIZE");
        }
        float rgb[3];
        if (!parseFloats(line, rgb, 3)) {
            return bad("expected three numbers");
        }
        // normalize to 0..1 with the domain
        for (int i = 0; i < 3; ++i) {
            const float range = domainMax[i] - domainMin[i];
            data.push_back(range > 0.0f ? (rgb[i] - domainMin[i]) / range : rgb[i]);
        }
    }
    if (size == 0) {
        return fail(error, "no LUT_3D_SIZE");
    }
    for (int i = 0; i < 3; ++i) {
        if (!(domainMax[i] > domainMin[i])) {
            return fail(error, "DOMAIN_MAX must be larger than DOMAIN_MIN");
        }
    }
    const size_t expected = static_cast<size_t>(size) * size * size * 3;
    if (data.size() != expected) {
        return fail(error, std::format("LUT_3D_SIZE {} needs {} data lines, the file has {}", size, expected / 3, data.size() / 3));
    }
    GradingLut source;
    source.size = size;
    source.rgb = std::move(data);
    if (size == GRADING_LUT_SIZE) {
        *out = std::move(source);
        return true;
    }
    GradingLut resampled;
    resampled.size = GRADING_LUT_SIZE;
    resampled.rgb.reserve(static_cast<size_t>(GRADING_LUT_SIZE) * GRADING_LUT_SIZE * GRADING_LUT_SIZE * 3);
    const float step = 1.0f / static_cast<float>(GRADING_LUT_SIZE - 1);
    for (uint32_t b = 0; b < GRADING_LUT_SIZE; ++b) {
        for (uint32_t g = 0; g < GRADING_LUT_SIZE; ++g) {
            for (uint32_t r = 0; r < GRADING_LUT_SIZE; ++r) {
                const glm::vec3 v = sampleLut(source, glm::vec3(static_cast<float>(r), static_cast<float>(g), static_cast<float>(b)) * step);
                resampled.rgb.insert(resampled.rgb.end(), {v.x, v.y, v.z});
            }
        }
    }
    *out = std::move(resampled);
    return true;
}

ColorGrading blendGrading(const ColorGrading &a, const ColorGrading &b, float t) {
    t = std::clamp(t, 0.0f, 1.0f);
    const ColorGrading identity;
    const ColorGrading &x = a.enabled ? a : identity;
    const ColorGrading &y = b.enabled ? b : identity;
    ColorGrading r;
    r.enabled = a.enabled || b.enabled;
    r.temperature = glm::mix(x.temperature, y.temperature, t);
    r.tint = glm::mix(x.tint, y.tint, t);
    r.lift = glm::mix(x.lift, y.lift, t);
    r.gamma = glm::mix(x.gamma, y.gamma, t);
    r.gain = glm::mix(x.gain, y.gain, t);
    r.contrast = glm::mix(x.contrast, y.contrast, t);
    r.saturation = glm::mix(x.saturation, y.saturation, t);
    // LUT: weights of each side's LUT (a side without a LUT has weight 0); the LUT of the heavier side is used, scaled by the
    // fraction that is LUT at all
    const float wa = (x.lut ? x.lutStrength : 0.0f) * (1.0f - t);
    const float wb = (y.lut ? y.lutStrength : 0.0f) * t;
    if (wa + wb > 0.0f) {
        r.lut = (wb >= wa) ? y.lut : x.lut;
        r.lutStrength = std::clamp(wa + wb, 0.0f, 1.0f);
    }
    return r;
}

float boxVolumeWeight(const float model[16], float blendDistance, const glm::vec3 &point) {
    glm::mat4 m;
    for (int i = 0; i < 16; ++i) {
        m[i / 4][i % 4] = model[i];
    }
    const glm::vec3 scale(glm::length(glm::vec3(m[0])), glm::length(glm::vec3(m[1])), glm::length(glm::vec3(m[2])));
    if (scale.x <= 0.0f || scale.y <= 0.0f || scale.z <= 0.0f) {
        return 0.0f;
    }
    const glm::vec3 local = glm::vec3(glm::inverse(m) * glm::vec4(point, 1.0f));
    const glm::vec3 inside = (glm::vec3(0.5f) - glm::abs(local)) * scale; // metres to each face
    const float distance = std::min(inside.x, std::min(inside.y, inside.z));
    if (distance < 0.0f) {
        return 0.0f;
    }
    return blendDistance <= 0.0f ? 1.0f : std::clamp(distance / blendDistance, 0.0f, 1.0f);
}

glm::vec3 gradeColor(const ColorGrading &g, glm::vec3 c) {
    if (!g.enabled) {
        return c;
    }
    c *= glm::vec3(1.0f + 0.3f * g.temperature, 1.0f - 0.3f * g.tint, 1.0f - 0.3f * g.temperature);
    c = c * g.gain;
    c = c + g.lift * (glm::vec3(1.0f) - c);
    c = glm::pow(glm::max(c, glm::vec3(0.0f)), 1.0f / glm::max(g.gamma, glm::vec3(0.01f)));
    c = 0.18f * glm::pow(glm::max(c, glm::vec3(0.0f)) / 0.18f, glm::vec3(std::max(g.contrast, 0.01f)));
    const float luma = glm::dot(c, glm::vec3(0.2126f, 0.7152f, 0.0722f));
    c = glm::clamp(glm::mix(glm::vec3(luma), c, g.saturation), 0.0f, 1.0f);
    if (g.lut && !g.lut->rgb.empty() && g.lutStrength > 0.0f) {
        const glm::vec3 encoded(srgbEncode(c.x), srgbEncode(c.y), srgbEncode(c.z));
        const glm::vec3 graded = glm::mix(encoded, sampleLut(*g.lut, encoded), g.lutStrength);
        c = glm::vec3(srgbDecode(graded.x), srgbDecode(graded.y), srgbDecode(graded.z));
    }
    return c;
}

} // namespace stok
