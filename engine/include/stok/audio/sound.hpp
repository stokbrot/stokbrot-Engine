#pragma once

#include "stok/core/export.hpp"

#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <vector>

// Decoded sound data (Task 7.9, decision 056): interleaved float samples in -1..1, 1 (mono) or 2 (stereo) channels. Depends on `core` only.
namespace stok {

struct SoundData {
    uint32_t sampleRate = 0;
    uint32_t channels = 0;
    std::vector<float> samples; // frames() * channels values
    uint64_t frames() const { return channels == 0 ? 0 : samples.size() / channels; }
    double seconds() const { return sampleRate == 0 ? 0.0 : static_cast<double>(frames()) / sampleRate; }
};

// RIFF/WAVE with PCM 8, 16, 24 or 32 bit or IEEE float 32 bit, 1 or 2 channels. A damaged or unsupported file gives nullopt and the reason.
STOK_API std::optional<SoundData> decodeWav(std::span<const uint8_t> bytes, std::string *error);
// Ogg Vorbis (stb_vorbis), whole file into memory; 3 or more channels keep the first two (Task 9.3).
STOK_API std::optional<SoundData> decodeOgg(std::span<const uint8_t> bytes, std::string *error);
// 32-bit float WAV (lossless; what the audio demo dump writes).
STOK_API std::vector<uint8_t> encodeWavFloat(const SoundData &sound);
// A mono sine of `frequency` Hz at `amplitude`, for tests and demos.
STOK_API SoundData makeToneSound(float frequency, float seconds, uint32_t sampleRate, float amplitude = 0.5f);

} // namespace stok
