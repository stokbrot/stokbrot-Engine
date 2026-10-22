// The audio mixer (Task 7.9): numeric tests on rendered samples. No device, no window.
#include "stok/audio/audio_mixer.hpp"
#include "stok/audio/sound.hpp"
#include "stok/core/frame_stats.hpp"

#include <doctest/doctest.h>

#include <algorithm>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <set>
#include <string>
#include <vector>

namespace {

using namespace stok;

constexpr uint32_t RATE = 48000;

std::unique_ptr<AudioMixer> makeMixer(uint32_t voices = 32, uint64_t seed = 1) {
    std::string error;
    auto mixer = AudioMixer::create({.sampleRate = RATE, .maxVoices = voices, .seed = seed}, &error);
    REQUIRE_MESSAGE(mixer != nullptr, error);
    return mixer;
}

SoundData constant(float value, size_t frames, uint32_t rate = RATE, uint32_t channels = 1) {
    SoundData s;
    s.sampleRate = rate;
    s.channels = channels;
    s.samples.assign(frames * channels, value);
    return s;
}

SoundData ramp(size_t frames, float perFrame, uint32_t rate = RATE) {
    SoundData s;
    s.sampleRate = rate;
    s.channels = 1;
    for (size_t i = 0; i < frames; ++i) {
        s.samples.push_back(static_cast<float>(i) * perFrame);
    }
    return s;
}

SoundId add(AudioMixer &mixer, const char *name, SoundData data) {
    std::string error;
    const SoundId id = mixer.addSound(name, std::move(data), &error);
    REQUIRE_MESSAGE(id.valid(), error);
    return id;
}

std::vector<float> render(AudioMixer &mixer, size_t frames) {
    std::vector<float> out(frames * 2, -9.0f);
    mixer.render(out);
    return out;
}

} // namespace

TEST_CASE("Sound: a float WAV survives encode and decode exactly") {
    SoundData tone = makeToneSound(440.0f, 0.01f, 44100);
    tone.channels = 2; // pretend stereo: 441 frames of 2 interleaved values would not fit, so halve the frames
    tone.samples.resize(tone.samples.size() / 2 * 2);
    const std::vector<uint8_t> bytes = encodeWavFloat(tone);
    std::string error;
    const auto back = decodeWav(bytes, &error);
    REQUIRE_MESSAGE(back.has_value(), error);
    CHECK(back->sampleRate == 44100);
    CHECK(back->channels == 2);
    CHECK(back->samples == tone.samples);
}

TEST_CASE("Sound: 16 bit PCM decodes to -1..1 and damaged files are refused") {
    auto wav = [](uint16_t channels, uint16_t bits, std::vector<uint8_t> data) {
        std::vector<uint8_t> b = {'R', 'I', 'F', 'F', 0, 0, 0, 0, 'W', 'A', 'V', 'E', 'f', 'm', 't', ' ', 16, 0, 0, 0, 1, 0, static_cast<uint8_t>(channels), 0};
        const uint32_t rate = 22050;
        for (int i = 0; i < 4; ++i) {
            b.push_back(static_cast<uint8_t>(rate >> (8 * i)));
        }
        const uint32_t byteRate = rate * channels * bits / 8;
        for (int i = 0; i < 4; ++i) {
            b.push_back(static_cast<uint8_t>(byteRate >> (8 * i)));
        }
        b.push_back(static_cast<uint8_t>(channels * bits / 8));
        b.push_back(0);
        b.push_back(static_cast<uint8_t>(bits));
        b.push_back(0);
        for (const char c : {'d', 'a', 't', 'a'}) {
            b.push_back(static_cast<uint8_t>(c));
        }
        for (int i = 0; i < 4; ++i) {
            b.push_back(static_cast<uint8_t>(data.size() >> (8 * i)));
        }
        b.insert(b.end(), data.begin(), data.end());
        return b;
    };
    std::string error;
    // 0, 16384, -32768, 32767 as little endian int16
    const auto ok = decodeWav(wav(1, 16, {0, 0, 0x00, 0x40, 0x00, 0x80, 0xFF, 0x7F}), &error);
    REQUIRE_MESSAGE(ok.has_value(), error);
    REQUIRE(ok->samples.size() == 4);
    CHECK(ok->sampleRate == 22050);
    CHECK(ok->samples[0] == 0.0f);
    CHECK(ok->samples[1] == 0.5f);
    CHECK(ok->samples[2] == -1.0f);
    CHECK(ok->samples[3] == doctest::Approx(32767.0f / 32768.0f));

    CHECK_FALSE(decodeWav(std::vector<uint8_t>{'n', 'o', 'p', 'e'}, &error).has_value());
    CHECK_FALSE(decodeWav(wav(3, 16, {0, 0, 0, 0, 0, 0}), &error).has_value()); // 3 channels
    CHECK(error.find("channels") != std::string::npos);
    std::vector<uint8_t> truncated = wav(1, 16, {0, 0, 0, 0});
    truncated.resize(truncated.size() - 2); // the data chunk claims 4 bytes, 2 are there
    CHECK_FALSE(decodeWav(truncated, &error).has_value());
    CHECK(error.find("bytes") != std::string::npos);
    CHECK_FALSE(decodeWav(wav(1, 16, {}), &error).has_value()); // no frames
}

TEST_CASE("Mixer: a 2D voice plays its samples at the voice volume and ends with the sound") {
    auto mixer = makeMixer();
    const SoundId id = add(*mixer, "c", constant(0.8f, 100));
    const VoiceId voice = mixer->play(id, {.volume = 0.5f});
    REQUIRE(voice.valid());
    CHECK(mixer->isPlaying(voice));
    const std::vector<float> out = render(*mixer, 150);
    for (size_t i = 0; i < 100; ++i) {
        REQUIRE(out[i * 2] == doctest::Approx(0.4f));
        REQUIRE(out[i * 2 + 1] == doctest::Approx(0.4f));
    }
    for (size_t i = 100; i < 150; ++i) {
        REQUIRE(out[i * 2] == 0.0f);
    }
    CHECK_FALSE(mixer->isPlaying(voice));
    CHECK(mixer->stats().voicesFinished == 1);
    CHECK(mixer->stats().voices == 0);
}

TEST_CASE("Mixer: voices add up and samples beyond full scale are clamped and counted") {
    auto mixer = makeMixer();
    const SoundId id = add(*mixer, "c", constant(0.7f, 50));
    mixer->play(id, {});
    mixer->play(id, {});
    const std::vector<float> out = render(*mixer, 50);
    CHECK(out[0] == 1.0f);
    CHECK(out[99] == 1.0f);
    const AudioStats s = mixer->stats();
    CHECK(s.clippedSamples == 100);
    CHECK(s.lastPeak == doctest::Approx(1.4f));
    CHECK(s.framesRendered == 50);
}

TEST_CASE("Mixer: a stereo sound keeps its channels in 2D") {
    auto mixer = makeMixer();
    SoundData s;
    s.sampleRate = RATE;
    s.channels = 2;
    for (int i = 0; i < 20; ++i) {
        s.samples.push_back(0.25f);
        s.samples.push_back(-0.5f);
    }
    mixer->play(add(*mixer, "st", std::move(s)), {});
    const std::vector<float> out = render(*mixer, 10);
    CHECK(out[0] == 0.25f);
    CHECK(out[1] == -0.5f);
}

TEST_CASE("Mixer: pitch and sample rate resample linearly") {
    auto mixer = makeMixer();
    // value(i) = 0.001 i: at pitch 2 the output frame k reads source position 2k, so out[k] = 0.002 k exactly (a linear interpolation of a line)
    const SoundId id = add(*mixer, "ramp", ramp(1000, 0.001f));
    mixer->play(id, {.pitch = 2.0f});
    std::vector<float> out = render(*mixer, 20);
    CHECK(out[10 * 2] == doctest::Approx(0.02f));
    CHECK(out[19 * 2] == doctest::Approx(0.038f));
    mixer->stopAll();
    // a 24 kHz sound on a 48 kHz mixer: half a source frame per output frame
    const SoundId slow = add(*mixer, "slow", ramp(1000, 0.001f, 24000));
    mixer->play(slow, {});
    out = render(*mixer, 20);
    CHECK(out[3 * 2] == doctest::Approx(0.0015f));
    CHECK(out[10 * 2] == doctest::Approx(0.005f));
    // and the sound lasts twice as long: 1000 frames at 24 kHz = 2000 output frames
    mixer->stopAll();
    mixer->play(slow, {});
    render(*mixer, 1990);
    CHECK(mixer->stats().voices == 1);
    render(*mixer, 20);
    CHECK(mixer->stats().voices == 0);
}

TEST_CASE("Mixer: a looping voice repeats until it is stopped") {
    auto mixer = makeMixer();
    const SoundId id = add(*mixer, "ramp", ramp(10, 0.1f));
    const VoiceId voice = mixer->play(id, {.loop = true});
    const std::vector<float> out = render(*mixer, 35);
    for (size_t i = 0; i < 35; ++i) {
        REQUIRE(out[i * 2] == doctest::Approx(0.1f * static_cast<float>(i % 10)));
    }
    CHECK(mixer->isPlaying(voice));
    CHECK(mixer->stop(voice));
    CHECK_FALSE(mixer->isPlaying(voice));
    CHECK_FALSE(mixer->stop(voice)); // a stale id is refused, not a crash
    CHECK(render(*mixer, 4)[0] == 0.0f);
}

TEST_CASE("Buses: volumes multiply down the tree, mute silences, bad requests are refused") {
    auto mixer = makeMixer();
    std::string error;
    const BusId sfx = mixer->addBus("sfx", MASTER_BUS, 0.5f, &error);
    REQUIRE_MESSAGE(sfx.valid(), error);
    const BusId footsteps = mixer->addBus("footsteps", sfx, 0.5f, &error);
    REQUIRE_MESSAGE(footsteps.valid(), error);
    CHECK(mixer->findBus("footsteps") == footsteps);
    CHECK(mixer->findBus("master") == MASTER_BUS);
    CHECK_FALSE(mixer->findBus("nope").valid());
    CHECK(mixer->busGain(footsteps) == doctest::Approx(0.25f));
    CHECK_FALSE(mixer->addBus("sfx", MASTER_BUS, 1.0f, &error).valid());
    CHECK_FALSE(mixer->addBus("x", BusId{99}, 1.0f, &error).valid());
    CHECK_FALSE(mixer->addBus("neg", MASTER_BUS, -1.0f, &error).valid());
    CHECK_FALSE(mixer->setBusVolume(footsteps, -0.1f));
    CHECK_FALSE(mixer->setBusVolume(BusId{99}, 1.0f));

    const SoundId id = add(*mixer, "c", constant(1.0f, 48000));
    mixer->play(id, {.bus = footsteps});
    CHECK(render(*mixer, 4)[0] == doctest::Approx(0.25f));
    CHECK(mixer->setBusVolume(MASTER_BUS, 0.5f));
    CHECK(mixer->busGain(footsteps) == doctest::Approx(0.125f));
    CHECK(mixer->setBusMuted(sfx, true));
    CHECK(mixer->busGain(footsteps) == 0.0f);
    render(*mixer, 4); // the ramp to silence
    CHECK(render(*mixer, 4)[0] == 0.0f);
    CHECK(mixer->setBusMuted(sfx, false));
    CHECK(mixer->busGain(footsteps) == doctest::Approx(0.125f));
    CHECK_FALSE(mixer->play(id, {.bus = BusId{99}}).valid());
}

TEST_CASE("Buses: a volume change ramps linearly over the next block instead of jumping") {
    auto mixer = makeMixer();
    const BusId bus = mixer->addBus("b", MASTER_BUS, 1.0f, nullptr);
    mixer->play(add(*mixer, "c", constant(1.0f, 48000)), {.bus = bus});
    render(*mixer, 8); // gains settle at 1
    mixer->setBusVolume(bus, 0.0f);
    const std::vector<float> out = render(*mixer, 10);
    for (size_t i = 0; i < 10; ++i) {
        REQUIRE(out[i * 2] == doctest::Approx(1.0f - static_cast<float>(i + 1) / 10.0f));
    }
    CHECK(render(*mixer, 4)[0] == 0.0f);
}

TEST_CASE("Spatial: distance attenuation follows the documented curve") {
    auto mixer = makeMixer();
    const SoundId id = add(*mixer, "c", constant(1.0f, 48000));
    const PlayParams base{.spatial = true, .minDistance = 1.0f, .maxDistance = 5.0f};
    auto gainAt = [&](float distance) {
        mixer->stopAll();
        PlayParams p = base;
        p.position = {0.0f, 0.0f, -distance}; // straight ahead of the default listener
        mixer->play(id, p);
        const std::vector<float> out = render(*mixer, 2);
        CHECK(out[0] == doctest::Approx(out[1]));
        return out[0];
    };
    CHECK(gainAt(0.5f) == doctest::Approx(1.0f)); // inside the minimum distance
    CHECK(gainAt(1.0f) == doctest::Approx(1.0f));
    CHECK(gainAt(2.0f) == doctest::Approx(0.5f * 0.75f)); // (1 / 2) * (1 - 1/4)
    CHECK(gainAt(4.0f) == doctest::Approx(0.25f * 0.25f)); // (1 / 4) * (1 - 3/4)
    CHECK(gainAt(5.0f) == 0.0f);
    CHECK(gainAt(40.0f) == 0.0f);
}

TEST_CASE("Spatial: pan follows the listener's right vector with constant power") {
    auto mixer = makeMixer();
    // a quarter scale source, so the 1.41 of a hard pan does not hit the output clamp; the ears are scaled back up
    const SoundId id = add(*mixer, "c", constant(0.25f, 48000));
    auto earsAt = [&](glm::vec3 position) {
        mixer->stopAll();
        mixer->play(id, {.spatial = true, .position = position, .minDistance = 100.0f, .maxDistance = 200.0f});
        const std::vector<float> out = render(*mixer, 2);
        return std::pair{out[0] * 4.0f, out[1] * 4.0f};
    };
    auto [centerL, centerR] = earsAt({0.0f, 0.0f, -3.0f});
    CHECK(centerL == doctest::Approx(1.0f));
    CHECK(centerR == doctest::Approx(1.0f));
    auto [rightL, rightR] = earsAt({3.0f, 0.0f, 0.0f});
    CHECK(rightL == doctest::Approx(0.0f).epsilon(1e-6));
    CHECK(rightR == doctest::Approx(std::sqrt(2.0f)));
    auto [leftL, leftR] = earsAt({-2.0f, 0.0f, 0.0f});
    CHECK(leftL == doctest::Approx(std::sqrt(2.0f)));
    CHECK(leftR == doctest::Approx(0.0f).epsilon(1e-6));
    auto [behindL, behindR] = earsAt({0.0f, 0.0f, 4.0f}); // behind pans like in front
    CHECK(behindL == doctest::Approx(1.0f));
    CHECK(behindR == doctest::Approx(1.0f));
    // halfway to the right: the power stays 2
    auto [halfL, halfR] = earsAt({1.0f, 0.0f, -1.0f});
    CHECK(halfL * halfL + halfR * halfR == doctest::Approx(2.0f));
    CHECK(halfR > halfL);

    // turning the listener to face +X puts a sound at -Z on its left
    mixer->setListener({.position = {0, 0, 0}, .forward = {1, 0, 0}, .up = {0, 1, 0}});
    auto [turnedL, turnedR] = earsAt({0.0f, 0.0f, -3.0f});
    CHECK(turnedL == doctest::Approx(std::sqrt(2.0f)));
    CHECK(turnedR == doctest::Approx(0.0f).epsilon(1e-6));
}

TEST_CASE("Spatial: a moving voice follows setVoicePosition and a stereo source is mixed to mono") {
    auto mixer = makeMixer();
    SoundData st = constant(0.25f, 48000, RATE, 2);
    for (size_t i = 0; i < st.samples.size(); i += 2) {
        st.samples[i + 1] = 0.5f; // left 0.25, right 0.5, mono mix 0.375
    }
    const VoiceId voice = mixer->play(add(*mixer, "st", std::move(st)), {.spatial = true, .position = {0, 0, -2}, .minDistance = 100.0f, .maxDistance = 200.0f});
    std::vector<float> out = render(*mixer, 2);
    CHECK(out[0] == doctest::Approx(0.375f));
    CHECK(out[1] == doctest::Approx(0.375f));
    CHECK(mixer->setVoicePosition(voice, {5, 0, 0}));
    render(*mixer, 2); // ramp
    out = render(*mixer, 2);
    CHECK(out[0] == doctest::Approx(0.0f).epsilon(1e-6));
    CHECK(out[1] == doctest::Approx(0.375f * std::sqrt(2.0f)));
    CHECK_FALSE(mixer->setVoicePosition(VoiceId{}, {0, 0, 0}));
}

TEST_CASE("Voices: a full mixer steals the lowest priority, then refuses lower priority newcomers") {
    auto mixer = makeMixer(4);
    const SoundId id = add(*mixer, "c", constant(0.1f, 480000));
    std::vector<VoiceId> low;
    for (int i = 0; i < 4; ++i) {
        low.push_back(mixer->play(id, {.priority = 1}));
        REQUIRE(low.back().valid());
    }
    CHECK(mixer->stats().voices == 4);
    // an equal priority newcomer takes the oldest of the equally quiet voices
    const VoiceId fifth = mixer->play(id, {.priority = 1});
    REQUIRE(fifth.valid());
    CHECK(mixer->stats().voicesStolen == 1);
    CHECK_FALSE(mixer->isPlaying(low[0])); // the oldest one went
    CHECK(mixer->isPlaying(low[1]));
    CHECK(mixer->isPlaying(fifth));
    // a lower priority newcomer is refused while everything is more important
    const VoiceId refused = mixer->play(id, {.priority = 0});
    CHECK_FALSE(refused.valid());
    CHECK(mixer->stats().voicesRejected == 1);
    CHECK(mixer->stats().voices == 4);
    // a higher priority one steals again
    const VoiceId boss = mixer->play(id, {.priority = 9});
    CHECK(boss.valid());
    CHECK(mixer->stats().voicesStolen == 2);
    CHECK(mixer->stats().voices == 4);
}

TEST_CASE("Voices: with equal priority the quietest voice is stolen first") {
    auto mixer = makeMixer(2);
    const SoundId id = add(*mixer, "c", constant(0.1f, 480000));
    const VoiceId loud = mixer->play(id, {.volume = 1.0f});
    const VoiceId quiet = mixer->play(id, {.volume = 0.1f});
    render(*mixer, 8);
    const VoiceId newcomer = mixer->play(id, {.volume = 0.5f});
    REQUIRE(newcomer.valid());
    CHECK(mixer->isPlaying(loud));
    CHECK_FALSE(mixer->isPlaying(quiet));
}

TEST_CASE("Voices: a voice that finished frees its slot without stealing") {
    auto mixer = makeMixer(1);
    const SoundId shortSound = add(*mixer, "short", constant(0.1f, 10));
    const VoiceId first = mixer->play(shortSound, {});
    render(*mixer, 20);
    CHECK_FALSE(mixer->isPlaying(first));
    const VoiceId second = mixer->play(shortSound, {});
    CHECK(second.valid());
    CHECK(mixer->stats().voicesStolen == 0);
    CHECK_FALSE(mixer->isPlaying(first)); // the reused slot does not revive the old id
}

TEST_CASE("Events: definitions are checked, picks never repeat in a row and a seed repeats the run") {
    auto run = [](uint64_t seed) {
        auto mixer = makeMixer(32, seed);
        add(*mixer, "a", constant(0.1f, 48000));
        add(*mixer, "b", constant(0.2f, 48000));
        add(*mixer, "c", constant(0.3f, 48000));
        std::string error;
        CHECK_FALSE(mixer->defineEvent({.name = "x", .sounds = {"a", "nope"}}, &error));
        CHECK(error.find("nope") != std::string::npos);
        CHECK_FALSE(mixer->defineEvent({.name = "x", .sounds = {"a"}, .bus = "nobus"}, &error));
        CHECK_FALSE(mixer->defineEvent({.name = "x", .sounds = {}}, &error));
        CHECK_FALSE(mixer->defineEvent({.name = "x", .sounds = {"a"}, .volumeVariation = 2.0f}, &error));
        REQUIRE_MESSAGE(mixer->defineEvent({.name = "step", .sounds = {"a", "b", "c"}}, &error), error);
        CHECK_FALSE(mixer->postEvent("unknown").valid());
        std::vector<float> picks;
        for (int i = 0; i < 300; ++i) {
            REQUIRE(mixer->postEvent("step").valid());
            picks.push_back(render(*mixer, 2)[0]);
            mixer->stopAll();
        }
        CHECK(mixer->stats().eventsPosted == 300);
        return picks;
    };
    const std::vector<float> one = run(7), again = run(7), other = run(8);
    CHECK(one == again);
    CHECK(one != other);
    std::set<int> seen;
    for (size_t i = 0; i < one.size(); ++i) {
        seen.insert(static_cast<int>(std::lround(one[i] * 10.0f)));
        if (i > 0) {
            REQUIRE(one[i] != one[i - 1]);
        }
    }
    CHECK(seen == std::set<int>{1, 2, 3});
}

TEST_CASE("Events: volume and pitch variation stay inside their ranges and use both sides") {
    auto mixer = makeMixer(64, 3);
    add(*mixer, "ramp", ramp(48000, 0.00001f));
    SoundEventDesc desc{.name = "hit", .sounds = {"ramp"}, .volume = 0.5f, .volumeVariation = 0.2f, .pitchVariation = 12.0f};
    REQUIRE(mixer->defineEvent(desc, nullptr));
    // out[k] = volume * pitch * 0.00001 * k, so out[100] / 0.001 is the product volume * pitch
    float minProduct = 10.0f, maxProduct = 0.0f;
    for (int i = 0; i < 200; ++i) {
        mixer->stopAll();
        mixer->postEvent("hit");
        const float product = render(*mixer, 101)[200] / (0.00001f * 100.0f);
        minProduct = std::min(minProduct, product);
        maxProduct = std::max(maxProduct, product);
    }
    // volume 0.5 * (0.8..1.2) * pitch 0.5..2 -> 0.2 .. 1.2
    CHECK(minProduct >= 0.5f * 0.8f * 0.5f - 1e-4f);
    CHECK(maxProduct <= 0.5f * 1.2f * 2.0f + 1e-4f);
    CHECK(minProduct < 0.4f);
    CHECK(maxProduct > 0.7f);
}

TEST_CASE("Events: maxInstances steals the event's own oldest voice and priorities pass through") {
    auto mixer = makeMixer(8);
    add(*mixer, "a", constant(0.1f, 480000));
    REQUIRE(mixer->defineEvent({.name = "shot", .sounds = {"a"}, .priority = 3, .maxInstances = 2}, nullptr));
    const VoiceId one = mixer->postEvent("shot");
    const VoiceId two = mixer->postEvent("shot");
    const VoiceId three = mixer->postEvent("shot");
    REQUIRE(three.valid());
    CHECK_FALSE(mixer->isPlaying(one));
    CHECK(mixer->isPlaying(two));
    CHECK(mixer->isPlaying(three));
    CHECK(mixer->stats().voices == 2);
    CHECK(mixer->stats().voicesStolen == 1);
}

TEST_CASE("Events: a spatial event is placed where it was posted and redefining replaces the event") {
    auto mixer = makeMixer();
    add(*mixer, "a", constant(1.0f, 48000));
    add(*mixer, "b", constant(0.5f, 48000));
    REQUIRE(mixer->defineEvent({.name = "boom", .sounds = {"a"}, .spatial = true, .minDistance = 1.0f, .maxDistance = 100.0f}, nullptr));
    mixer->postEvent("boom", {.position = {4.0f, 0.0f, 0.0f}});
    std::vector<float> out = render(*mixer, 2);
    CHECK(out[0] == doctest::Approx(0.0f).epsilon(1e-6));
    CHECK(out[1] > 0.0f);
    mixer->stopAll();
    REQUIRE(mixer->defineEvent({.name = "boom", .sounds = {"b"}}, nullptr));
    mixer->postEvent("boom", {.volume = 0.5f});
    out = render(*mixer, 2);
    CHECK(out[0] == doctest::Approx(0.25f));
    CHECK(out[1] == doctest::Approx(0.25f));
}

TEST_CASE("Mixer: bad input is refused and stats reach the frame stats") {
    auto mixer = makeMixer();
    std::string error;
    CHECK_FALSE(AudioMixer::create({.sampleRate = 100}, &error));
    CHECK_FALSE(AudioMixer::create({.maxVoices = 0}, &error));
    CHECK_FALSE(mixer->addSound("empty", SoundData{}, &error).valid());
    CHECK_FALSE(mixer->addSound("", constant(0.1f, 10), &error).valid());
    CHECK(mixer->addSound("a", constant(0.1f, 10), &error).valid());
    CHECK_FALSE(mixer->addSound("a", constant(0.1f, 10), &error).valid()); // duplicate
    CHECK_FALSE(mixer->addSound("six", constant(0.1f, 10, RATE, 6), &error).valid());
    CHECK_FALSE(mixer->play(SoundId{}, {}).valid());
    CHECK_FALSE(mixer->play(SoundId{42}, {}).valid());
    CHECK(mixer->findSound("a").valid());
    CHECK_FALSE(mixer->findSound("b").valid());
    mixer->play(mixer->findSound("a"), {});
    render(*mixer, 5);
    FrameStats frameStats;
    mixer->reportStats(frameStats);
    const std::filesystem::path file = std::filesystem::temp_directory_path() / "stok_audio_stats_test.json";
    REQUIRE_MESSAGE(frameStats.writeJson(file, &error), error);
    std::ifstream in(file);
    const std::string json((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    in.close();
    std::filesystem::remove(file);
    for (const char *name : {"audio.sounds", "audio.buses", "audio.voices", "audio.voicesStarted", "audio.voicesStolen", "audio.voicesRejected",
                             "audio.framesRendered", "audio.clippedSamples", "audio.renderMicros", "audio.peakPermille"}) {
        CHECK_MESSAGE(json.find(name) != std::string::npos, name);
    }
}

TEST_CASE("Mixer: an odd trailing sample is zeroed and an empty buffer is fine") {
    auto mixer = makeMixer();
    mixer->play(add(*mixer, "c", constant(0.5f, 100)), {});
    std::vector<float> out(7, 5.0f);
    mixer->render(out);
    CHECK(out[6] == 0.0f);
    CHECK(out[4] == 0.5f);
    std::vector<float> none;
    mixer->render(none);
}
