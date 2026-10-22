#include "stok/render/hdr_image.hpp"

#include <cmath>
#include <cstring>
#include <format>
#include <sstream>

namespace stok {

namespace {

bool failWith(std::string *error, const std::string &message) {
    if (error != nullptr) {
        *error = message;
    }
    return false;
}

} // namespace

bool decodeRadianceHdr(std::span<const uint8_t> bytes, HdrImage *out, std::string *error) {
    size_t pos = 0;
    // header: lines until an empty one
    const auto readLine = [&](std::string *line) {
        line->clear();
        while (pos < bytes.size() && bytes[pos] != '\n') {
            line->push_back(static_cast<char>(bytes[pos++]));
        }
        if (pos >= bytes.size()) {
            return false;
        }
        ++pos; // the newline
        return true;
    };
    std::string line;
    if (!readLine(&line) || (line.rfind("#?RADIANCE", 0) != 0 && line.rfind("#?RGBE", 0) != 0)) {
        return failWith(error, "not a Radiance .hdr file (missing the #?RADIANCE signature)");
    }
    bool rgbe = false;
    while (true) {
        if (!readLine(&line)) {
            return failWith(error, "the .hdr header is truncated");
        }
        if (line.empty()) {
            break;
        }
        if (line.rfind("FORMAT=", 0) == 0) {
            if (line != "FORMAT=32-bit_rle_rgbe") {
                return failWith(error, std::format("unsupported .hdr {}", line));
            }
            rgbe = true;
        }
    }
    (void)rgbe; // files without a FORMAT line are RGBE too
    if (!readLine(&line)) {
        return failWith(error, "the .hdr resolution line is missing");
    }
    int height = 0;
    int width = 0;
    std::string yAxis;
    std::string xAxis;
    std::istringstream resolution(line);
    if (!(resolution >> yAxis >> height >> xAxis >> width) || yAxis != "-Y" || xAxis != "+X") {
        return failWith(error, std::format("unsupported .hdr orientation '{}' (only -Y height +X width)", line));
    }
    if (width <= 0 || height <= 0 || width > 32768 || height > 32768) {
        return failWith(error, std::format(".hdr size {} x {} is out of range", width, height));
    }

    std::vector<uint8_t> scanline(static_cast<size_t>(width) * 4);
    HdrImage image;
    image.width = static_cast<uint32_t>(width);
    image.height = static_cast<uint32_t>(height);
    image.rgb.resize(static_cast<size_t>(width) * height * 3);
    for (int y = 0; y < height; ++y) {
        if (pos + 4 > bytes.size()) {
            return failWith(error, "the .hdr pixel data is truncated");
        }
        const bool rle = width >= 8 && width < 32768 && bytes[pos] == 2 && bytes[pos + 1] == 2 && (bytes[pos + 2] & 0x80) == 0;
        if (rle) {
            if (((static_cast<int>(bytes[pos + 2]) << 8) | bytes[pos + 3]) != width) {
                return failWith(error, "a .hdr scanline has the wrong width");
            }
            pos += 4;
            for (int channel = 0; channel < 4; ++channel) {
                int x = 0;
                while (x < width) {
                    if (pos >= bytes.size()) {
                        return failWith(error, "the .hdr pixel data is truncated");
                    }
                    int count = bytes[pos++];
                    if (count > 128) { // a run of one value
                        count -= 128;
                        if (pos >= bytes.size() || x + count > width) {
                            return failWith(error, "a .hdr run is broken");
                        }
                        const uint8_t value = bytes[pos++];
                        for (int i = 0; i < count; ++i) {
                            scanline[static_cast<size_t>(x++) * 4 + channel] = value;
                        }
                    } else { // `count` literal values
                        if (count == 0 || pos + count > bytes.size() || x + count > width) {
                            return failWith(error, "a .hdr run is broken");
                        }
                        for (int i = 0; i < count; ++i) {
                            scanline[static_cast<size_t>(x++) * 4 + channel] = bytes[pos++];
                        }
                    }
                }
            }
        } else {
            if (pos + static_cast<size_t>(width) * 4 > bytes.size()) {
                return failWith(error, "the .hdr pixel data is truncated");
            }
            std::memcpy(scanline.data(), bytes.data() + pos, scanline.size());
            pos += scanline.size();
        }
        for (int x = 0; x < width; ++x) {
            const uint8_t *texel = &scanline[static_cast<size_t>(x) * 4];
            float *dst = &image.rgb[(static_cast<size_t>(y) * width + x) * 3];
            if (texel[3] == 0) {
                dst[0] = dst[1] = dst[2] = 0.0f;
            } else {
                const float scale = std::ldexp(1.0f, static_cast<int>(texel[3]) - (128 + 8));
                dst[0] = static_cast<float>(texel[0]) * scale;
                dst[1] = static_cast<float>(texel[1]) * scale;
                dst[2] = static_cast<float>(texel[2]) * scale;
            }
        }
    }
    *out = std::move(image);
    return true;
}

} // namespace stok
