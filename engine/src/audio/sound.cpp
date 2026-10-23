#include "stok/audio/sound.hpp"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <format>

// stb_vorbis (public domain, vcpkg port stb) is compiled in stb_vorbis_impl.cpp without warnings.
extern "C" int stb_vorbis_decode_memory(const unsigned char *mem, int len, int *channels, int *sample_rate, short **output);

namespace stok {

namespace {

uint32_t readU32(const uint8_t *p) {
    return static_cast<uint32_t>(p[0]) | static_cast<uint32_t>(p[1]) << 8 | static_cast<uint32_t>(p[2]) << 16 | static_cast<uint32_t>(p[3]) << 24;
}
uint16_t readU16(const uint8_t *p) {
    return static_cast<uint16_t>(p[0] | p[1] << 8);
}
void putU32(std::vector<uint8_t> &out, uint32_t v) {
    for (int i = 0; i < 4; ++i) {
        out.push_back(static_cast<uint8_t>(v >> (8 * i)));
    }
}
void putU16(std::vector<uint8_t> &out, uint16_t v) {
    out.push_back(static_cast<uint8_t>(v));
    out.push_back(static_cast<uint8_t>(v >> 8));
}
void putTag(std::vector<uint8_t> &out, const char *tag) {
    out.insert(out.end(), tag, tag + 4);
}

std::optional<SoundData> fail(std::string *error, const std::string &message) {
    if (error != nullptr) {
        *error = message;
    }
    return std::nullopt;
}

} // namespace

std::optional<SoundData> decodeWav(std::span<const uint8_t> bytes, std::string *error) {
    if (bytes.size() < 12 || std::memcmp(bytes.data(), "RIFF", 4) != 0 || std::memcmp(bytes.data() + 8, "WAVE", 4) != 0) {
        return fail(error, "not a RIFF/WAVE file");
    }
    uint16_t format = 0, channels = 0, bits = 0;
    uint32_t rate = 0;
    bool haveFormat = false;
    const uint8_t *data = nullptr;
    size_t dataSize = 0;
    size_t pos = 12;
    while (pos + 8 <= bytes.size()) {
        const uint8_t *chunk = bytes.data() + pos;
        const size_t size = readU32(chunk + 4);
        const size_t body = pos + 8;
        if (size > bytes.size() - body) {
            return fail(error, std::format("chunk '{}' is {} bytes but only {} are left", std::string(reinterpret_cast<const char *>(chunk), 4), size, bytes.size() - body));
        }
        if (std::memcmp(chunk, "fmt ", 4) == 0) {
            if (size < 16) {
                return fail(error, "fmt chunk is too small");
            }
            format = readU16(bytes.data() + body);
            channels = readU16(bytes.data() + body + 2);
            rate = readU32(bytes.data() + body + 4);
            bits = readU16(bytes.data() + body + 14);
            if (format == 0xFFFE && size >= 26) { // WAVE_FORMAT_EXTENSIBLE: the real format is the first word of the sub-format GUID
                format = readU16(bytes.data() + body + 24);
            }
            haveFormat = true;
        } else if (std::memcmp(chunk, "data", 4) == 0) {
            data = bytes.data() + body;
            dataSize = size;
        }
        pos = body + size + (size & 1); // chunks are word aligned
    }
    if (!haveFormat) {
        return fail(error, "no fmt chunk");
    }
    if (data == nullptr) {
        return fail(error, "no data chunk");
    }
    if (channels < 1 || channels > 2) {
        return fail(error, std::format("{} channels are not supported (1 or 2)", channels));
    }
    if (rate < 8000 || rate > 192000) {
        return fail(error, std::format("sample rate {} is outside 8000..192000", rate));
    }
    const bool isFloat = format == 3 && bits == 32;
    const bool isPcm = format == 1 && (bits == 8 || bits == 16 || bits == 24 || bits == 32);
    if (!isFloat && !isPcm) {
        return fail(error, std::format("format {} with {} bits is not supported (PCM 8/16/24/32 or float 32)", format, bits));
    }
    const size_t bytesPerSample = bits / 8;
    const size_t count = dataSize / bytesPerSample / channels * channels; // whole frames only
    if (count == 0) {
        return fail(error, "no sound data");
    }
    SoundData sound;
    sound.sampleRate = rate;
    sound.channels = channels;
    sound.samples.resize(count);
    for (size_t i = 0; i < count; ++i) {
        const uint8_t *p = data + i * bytesPerSample;
        float v = 0.0f;
        if (isFloat) {
            std::memcpy(&v, p, 4);
        } else if (bits == 8) {
            v = (static_cast<float>(p[0]) - 128.0f) / 128.0f;
        } else if (bits == 16) {
            v = static_cast<float>(static_cast<int16_t>(readU16(p))) / 32768.0f;
        } else if (bits == 24) {
            int32_t s = p[0] | p[1] << 8 | p[2] << 16;
            if (s & 0x800000) {
                s -= 0x1000000;
            }
            v = static_cast<float>(s) / 8388608.0f;
        } else {
            v = static_cast<float>(static_cast<double>(static_cast<int32_t>(readU32(p))) / 2147483648.0);
        }
        sound.samples[i] = std::isfinite(v) ? v : 0.0f;
    }
    return sound;
}

std::vector<uint8_t> encodeWavFloat(const SoundData &sound) {
    const uint32_t dataSize = static_cast<uint32_t>(sound.samples.size() * 4);
    std::vector<uint8_t> out;
    out.reserve(44 + dataSize);
    putTag(out, "RIFF");
    putU32(out, 36 + dataSize);
    putTag(out, "WAVE");
    putTag(out, "fmt ");
    putU32(out, 16);
    putU16(out, 3); // IEEE float
    putU16(out, static_cast<uint16_t>(sound.channels));
    putU32(out, sound.sampleRate);
    putU32(out, sound.sampleRate * sound.channels * 4);
    putU16(out, static_cast<uint16_t>(sound.channels * 4));
    putU16(out, 32);
    putTag(out, "data");
    putU32(out, dataSize);
    const size_t at = out.size();
    out.resize(at + dataSize);
    if (dataSize > 0) {
        std::memcpy(out.data() + at, sound.samples.data(), dataSize);
    }
    return out;
}

SoundData makeToneSound(float frequency, float seconds, uint32_t sampleRate, float amplitude) {
    SoundData sound;
    sound.sampleRate = sampleRate;
    sound.channels = 1;
    const size_t frames = static_cast<size_t>(std::max(0.0f, seconds) * static_cast<float>(sampleRate));
    sound.samples.resize(frames);
    constexpr double TWO_PI = 6.283185307179586;
    for (size_t i = 0; i < frames; ++i) {
        sound.samples[i] = amplitude * static_cast<float>(std::sin(TWO_PI * frequency * static_cast<double>(i) / sampleRate));
    }
    return sound;
}

std::optional<SoundData> decodeOgg(std::span<const uint8_t> bytes, std::string *error) {
    int channels = 0;
    int rate = 0;
    short *pcm = nullptr;
    const int frames = stb_vorbis_decode_memory(bytes.data(), static_cast<int>(bytes.size()), &channels, &rate, &pcm);
    if (frames <= 0 || pcm == nullptr) {
        if (error) {
            *error = "not a decodable Ogg Vorbis file";
        }
        return std::nullopt;
    }
    SoundData sound;
    sound.sampleRate = static_cast<uint32_t>(rate);
    sound.channels = static_cast<uint32_t>(std::min(channels, 2));
    sound.samples.resize(static_cast<size_t>(frames) * sound.channels);
    for (int i = 0; i < frames; ++i) {
        for (uint32_t c = 0; c < sound.channels; ++c) { // more than two channels: the first two are kept
            sound.samples[static_cast<size_t>(i) * sound.channels + c] = pcm[static_cast<size_t>(i) * static_cast<size_t>(channels) + c] / 32768.0f;
        }
    }
    free(pcm);
    return sound;
}

} // namespace stok
