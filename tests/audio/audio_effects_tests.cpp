// Audio spaces (Task 13.9, decision 135): reverb, Doppler and occlusion on rendered samples. No device, no window.
#include "stok/audio/audio_mixer.hpp"
#include "stok/audio/sound.hpp"

#include <doctest/doctest.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <numbers>
#include <string>
#include <vector>

namespace {

using namespace stok;

constexpr uint32_t RATE = 48000;

std::unique_ptr<AudioMixer> makeMixer() {
    std::string error;
    auto mixer = AudioMixer::create({.sampleRate = RATE, .maxVoices = 8, .seed = 1}, &error);
    REQUIRE_MESSAGE(mixer != nullptr, error);
    return mixer;
}

SoundId add(AudioMixer &mixer, const char *name, SoundData data) {
    std::string error;
    const SoundId id = mixer.addSound(name, std::move(data), &error);
    REQUIRE_MESSAGE(id.valid(), error);
    return id;
}

SoundData sine(float hz, float amplitude, size_t frames) {
    SoundData s;
    s.sampleRate = RATE;
    s.channels = 1;
    for (size_t i = 0; i < frames; ++i) {
        s.samples.push_back(amplitude * std::sin(2.0f * std::numbers::pi_v<float> * hz * static_cast<float>(i) / static_cast<float>(RATE)));
    }
    return s;
}

SoundData constant(float value, size_t frames) {
    SoundData s;
    s.sampleRate = RATE;
    s.channels = 1;
    s.samples.assign(frames, value);
    return s;
}

SoundData ramp(size_t frames, float perFrame) {
    SoundData s;
    s.sampleRate = RATE;
    s.channels = 1;
    for (size_t i = 0; i < frames; ++i) {
        s.samples.push_back(static_cast<float>(i) * perFrame);
    }
    return s;
}

std::vector<float> render(AudioMixer &mixer, size_t frames) {
    std::vector<float> out(frames * 2, -9.0f);
    mixer.render(out);
    return out;
}

float rms(const std::vector<float> &stereo, size_t from, size_t to) { // frames [from, to)
    double sum = 0.0;
    for (size_t i = from * 2; i < to * 2; ++i) {
        sum += static_cast<double>(stereo[i]) * stereo[i];
    }
    return static_cast<float>(std::sqrt(sum / static_cast<double>((to - from) * 2)));
}

PlayParams at(const glm::vec3 &position, bool loop = true) {
    PlayParams p;
    p.spatial = true;
    p.loop = loop;
    p.position = position;
    p.minDistance = 200.0f; // no distance attenuation in these tests
    p.maxDistance = 400.0f;
    return p;
}

// Largest difference between two neighbouring samples of the same channel
float maxStep(const std::vector<float> &stereo) {
    float step = 0.0f;
    for (size_t i = 2; i < stereo.size(); ++i) {
        step = std::max(step, std::fabs(stereo[i] - stereo[i - 2]));
    }
    return step;
}

} // namespace

TEST_CASE("Audio reverb: an impulse rings, then decays, and a bigger room rings longer") {
    auto tailAfter = [](float roomSize) {
        Reverb reverb(RATE);
        reverb.setParams({roomSize, 0.5f, 1.0f});
        std::vector<float> left;
        for (size_t i = 0; i < RATE * 4; ++i) {
            float l = 0.0f, r = 0.0f;
            reverb.process(i == 0 ? 1.0f : 0.0f, l, r);
            REQUIRE(std::isfinite(l));
            REQUIRE(std::isfinite(r));
            left.push_back(l);
        }
        auto energy = [&](double from, double to) {
            double e = 0.0;
            for (auto i = static_cast<size_t>(from * RATE); i < static_cast<size_t>(to * RATE); ++i) {
                e += static_cast<double>(left[i]) * left[i];
            }
            return e;
        };
        return std::array<double, 3>{energy(0.0, 0.5), energy(1.0, 1.5), energy(3.5, 4.0)};
    };
    const auto small = tailAfter(0.2f);
    const auto big = tailAfter(0.9f);
    CHECK(small[0] > 0.0);            // it rings
    CHECK(small[1] < small[0] * 0.5); // it decays
    CHECK(big[2] < big[0] * 0.05);    // even the big room dies away
    CHECK(big[1] > small[1] * 5.0);   // the bigger room still rings at 1 s
}

TEST_CASE("Audio doppler: the pitch factor for a known speed") {
    const DopplerSettings s;
    const glm::vec3 origin{0.0f};
    CHECK(dopplerRatio(origin, glm::vec3(0.0f), {100.0f, 0.0f, 0.0f}, glm::vec3(0.0f), s) == doctest::Approx(1.0f));
    // A source 100 m away approaching at c / 10: f' = f * c / (c - c / 10)
    CHECK(dopplerRatio(origin, glm::vec3(0.0f), {100.0f, 0.0f, 0.0f}, {-34.3f, 0.0f, 0.0f}, s) == doctest::Approx(1.0f / 0.9f).epsilon(1e-4));
    // ... and receding
    CHECK(dopplerRatio(origin, glm::vec3(0.0f), {100.0f, 0.0f, 0.0f}, {34.3f, 0.0f, 0.0f}, s) == doctest::Approx(1.0f / 1.1f).epsilon(1e-4));
    // A listener running towards a still source at c / 10: f' = f * (c + c / 10) / c
    CHECK(dopplerRatio(origin, {34.3f, 0.0f, 0.0f}, {100.0f, 0.0f, 0.0f}, glm::vec3(0.0f), s) == doctest::Approx(1.1f).epsilon(1e-4));
    // Sideways motion does not shift the pitch
    CHECK(dopplerRatio(origin, glm::vec3(0.0f), {100.0f, 0.0f, 0.0f}, {0.0f, 0.0f, 50.0f}, s) == doctest::Approx(1.0f));
    // Faster than sound is clamped, and the settings can switch it off or scale it
    CHECK(dopplerRatio(origin, glm::vec3(0.0f), {100.0f, 0.0f, 0.0f}, {-1000.0f, 0.0f, 0.0f}, s) == doctest::Approx(s.maxRatio));
    DopplerSettings off;
    off.enabled = false;
    CHECK(dopplerRatio(origin, glm::vec3(0.0f), {100.0f, 0.0f, 0.0f}, {-34.3f, 0.0f, 0.0f}, off) == 1.0f);
    DopplerSettings half;
    half.scale = 0.5f;
    CHECK(dopplerRatio(origin, glm::vec3(0.0f), {100.0f, 0.0f, 0.0f}, {-68.6f, 0.0f, 0.0f}, half) == doctest::Approx(1.0f / 0.9f).epsilon(1e-4));
}

TEST_CASE("Audio doppler: a moving voice plays the sound faster by the factor") {
    auto lastSample = [](const glm::vec3 &velocity) {
        auto mixer = makeMixer();
        const SoundId id = add(*mixer, "ramp", ramp(RATE, 1e-5f));
        PlayParams p = at({100.0f, 0.0f, 0.0f}, false);
        p.velocity = velocity;
        mixer->play(id, p);
        const auto out = render(*mixer, 4800);
        return std::max(out[out.size() - 2], out[out.size() - 1]);
    };
    const float still = lastSample(glm::vec3(0.0f));
    const float approaching = lastSample({-34.3f, 0.0f, 0.0f});
    REQUIRE(still > 0.0f);
    CHECK(approaching / still == doctest::Approx(1.0f / 0.9f).epsilon(0.01));
}

TEST_CASE("Audio occlusion: an occluded voice is quieter and duller, and it recovers") {
    auto mixer = makeMixer();
    const SoundId low = add(*mixer, "low", constant(0.5f, RATE));
    const VoiceId voice = mixer->play(low, at({0.0f, 0.0f, -3.0f}));
    render(*mixer, 4800);
    const float open = rms(render(*mixer, 4800), 0, 4800);
    REQUIRE(open > 0.1f);

    REQUIRE(mixer->setVoiceOcclusion(voice, 1.0f));
    std::vector<float> blocked;
    for (int i = 0; i < 100; ++i) { // 1 s in blocks of 480 frames: the smoothing needs a few blocks
        blocked = render(*mixer, 480);
    }
    CHECK(mixer->stats().occludedVoices == 1);
    CHECK(rms(blocked, 0, 480) == doctest::Approx(open * 0.5f).epsilon(0.05)); // the default gain, a constant passes the low-pass

    REQUIRE(mixer->setVoiceOcclusion(voice, 0.0f));
    for (int i = 0; i < 100; ++i) {
        blocked = render(*mixer, 480);
    }
    CHECK(rms(blocked, 0, 480) == doctest::Approx(open).epsilon(0.02));
    CHECK(mixer->stats().occludedVoices == 0);

    // High frequencies lose far more than the gain alone
    auto highRms = [](float occlusion) {
        auto m = makeMixer();
        const SoundId id = add(*m, "high", sine(8000.0f, 0.5f, RATE));
        const VoiceId v = m->play(id, at({0.0f, 0.0f, -3.0f}));
        m->setVoiceOcclusion(v, occlusion);
        render(*m, 4800);
        return rms(render(*m, 4800), 0, 4800);
    };
    CHECK(highRms(1.0f) < highRms(0.0f) * 0.15f);
    CHECK_FALSE(mixer->setVoiceOcclusion(VoiceId{}, 1.0f));
}

TEST_CASE("Audio reverb: the send feeds a tail that outlives the sound") {
    auto mixer = makeMixer();
    const SoundId id = add(*mixer, "beep", sine(440.0f, 0.5f, 4800));
    mixer->setReverb({0.8f, 0.3f, 0.6f}, 1.0f);
    mixer->play(id, at({0.0f, 0.0f, -3.0f}, false));
    for (int i = 0; i < 10; ++i) {
        render(*mixer, 480); // the 100 ms sound
    }
    const auto after = render(*mixer, 9600);
    CHECK(rms(after, 4800, 9600) > 1e-4f); // 0.2 to 0.3 s after the sound ended
    CHECK(mixer->stats().reverbActive == 1);

    auto dry = makeMixer();
    dry->play(add(*dry, "beep", sine(440.0f, 0.5f, 4800)), at({0.0f, 0.0f, -3.0f}, false));
    for (int i = 0; i < 10; ++i) {
        render(*dry, 480);
    }
    CHECK(rms(render(*dry, 9600), 4800, 9600) == 0.0f);
    CHECK(dry->stats().reverbActive == 0);
}

TEST_CASE("Audio effects: no clicks when a zone or the occlusion changes") {
    auto mixer = makeMixer();
    const SoundId id = add(*mixer, "tone", sine(220.0f, 0.3f, RATE));
    const VoiceId voice = mixer->play(id, at({0.0f, 0.0f, -3.0f}));
    std::vector<float> all;
    for (int block = 0; block < 400; ++block) {
        if (block % 40 == 20) { // zones and occlusion flip every 0.4 s, between blocks
            const bool on = block % 80 == 20;
            mixer->setReverb({on ? 0.9f : 0.3f, on ? 0.2f : 0.8f, 0.5f}, on ? 1.0f : 0.0f);
            mixer->setVoiceOcclusion(voice, on ? 1.0f : 0.0f);
        }
        const auto out = render(*mixer, 480);
        all.insert(all.end(), out.begin(), out.end());
    }
    const float base = 0.3f * 2.0f * std::numbers::pi_v<float> * 220.0f / static_cast<float>(RATE); // the sine's own steepest step
    CHECK(maxStep(all) < base * 2.0f);

    // The reverb tail itself also fades without a jump when the send is switched off
    auto m2 = makeMixer();
    m2->setReverb({0.9f, 0.2f, 0.8f}, 1.0f);
    m2->play(add(*m2, "tone", sine(220.0f, 0.3f, RATE)), at({0.0f, 0.0f, -3.0f}));
    std::vector<float> all2;
    for (int block = 0; block < 100; ++block) {
        if (block == 50) {
            m2->setReverb({0.9f, 0.2f, 0.8f}, 0.0f);
        }
        const auto out = render(*m2, 480);
        all2.insert(all2.end(), out.begin(), out.end());
    }
    CHECK(maxStep(all2) < base * 2.0f);
}

TEST_CASE("Audio effects: the one-pole coefficient grows with the cutoff and stays in range") {
    CHECK(onePoleCoefficient(100.0f, RATE) < onePoleCoefficient(1000.0f, RATE));
    CHECK(onePoleCoefficient(1.0f, RATE) > 0.0f);
    CHECK(onePoleCoefficient(1e9f, RATE) <= 1.0f);
}
