#include "audio_demo.hpp"

#include "exit_codes.hpp"
#include "stok/audio/audio_mixer.hpp"
#include "stok/audio/sound.hpp"
#include "stok/core/frame_stats.hpp"
#include "stok/core/log.hpp"
#include "stok/platform/audio_output.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <fstream>
#include <thread>

STOK_DECLARE_LOG_CATEGORY(Player)

namespace stok::player {

namespace {

constexpr uint32_t RATE = 48000;
constexpr double ORBIT_SECONDS = 6.0;
constexpr float ORBIT_RADIUS = 4.0f;
constexpr double STEP_INTERVAL = 0.5;

// A short decaying thump
SoundData makeThump(float frequency) {
    SoundData s = makeToneSound(frequency, 0.15f, RATE, 0.8f);
    for (size_t i = 0; i < s.samples.size(); ++i) {
        s.samples[i] *= std::exp(-24.0f * static_cast<float>(i) / RATE);
    }
    return s;
}

struct Demo {
    AudioMixer &mixer;
    VoiceId hum;
    double nextStep = 0.0;
    int stepCount = 0;

    bool setup(std::string *error) {
        const BusId music = mixer.addBus("music", MASTER_BUS, 0.5f, error);
        const BusId sfx = mixer.addBus("sfx", MASTER_BUS, 1.0f, error);
        if (!music.valid() || !sfx.valid()) {
            return false;
        }
        const SoundData tone = makeToneSound(220.0f, 1.0f, RATE, 0.5f); // 220 whole cycles: loops without a click
        if (!mixer.addSound("hum", tone, error).valid() || !mixer.addSound("thump_a", makeThump(110.0f), error).valid() ||
            !mixer.addSound("thump_b", makeThump(140.0f), error).valid() || !mixer.addSound("thump_c", makeThump(170.0f), error).valid()) {
            return false;
        }
        SoundEventDesc step;
        step.name = "step";
        step.sounds = {"thump_a", "thump_b", "thump_c"};
        step.bus = "sfx";
        step.volume = 0.8f;
        step.volumeVariation = 0.2f;
        step.pitchVariation = 1.0f;
        step.spatial = true;
        step.maxDistance = 30.0f;
        step.maxInstances = 4;
        if (!mixer.defineEvent(step, error)) {
            return false;
        }
        PlayParams params;
        params.bus = music;
        params.loop = true;
        params.spatial = true;
        params.position = {0.0f, 0.0f, -ORBIT_RADIUS};
        params.maxDistance = 30.0f;
        hum = mixer.play(mixer.findSound("hum"), params);
        return hum.valid();
    }

    // Moves the orbit and posts the footsteps due by time `t` (seconds)
    void update(double t) {
        const float angle = static_cast<float>(2.0 * 3.14159265358979 * t / ORBIT_SECONDS);
        mixer.setVoicePosition(hum, {ORBIT_RADIUS * std::sin(angle), 0.0f, -ORBIT_RADIUS * std::cos(angle)});
        while (nextStep <= t) {
            mixer.postEvent("step", {.position = {stepCount % 2 == 0 ? -2.0f : 2.0f, 0.0f, -1.0f}});
            ++stepCount;
            nextStep += STEP_INTERVAL;
        }
    }
};

} // namespace

int runAudioDemo(const CommandLine &options) {
    const double seconds = *options.audioDemo;
    std::string error;
    auto mixer = AudioMixer::create({.sampleRate = RATE, .maxVoices = 16, .seed = options.seed == 0 ? 1 : options.seed}, &error);
    if (mixer == nullptr) {
        STOK_LOG_ERROR(Player, "{}", error);
        return EXIT_RUNTIME_FAILURE;
    }
    Demo demo{*mixer, {}};
    if (!demo.setup(&error)) {
        STOK_LOG_ERROR(Player, "audio demo setup: {}", error);
        return EXIT_RUNTIME_FAILURE;
    }

    constexpr uint32_t BLOCK = 480; // 10 ms
    std::vector<float> block(BLOCK * 2);
    bool played = false;
    if (options.audioDump || options.headless) {
        SoundData out;
        out.sampleRate = RATE;
        out.channels = 2;
        const uint64_t blocks = static_cast<uint64_t>(std::llround(seconds * RATE / BLOCK));
        for (uint64_t i = 0; i < blocks; ++i) {
            demo.update(static_cast<double>(i * BLOCK) / RATE);
            mixer->render(block);
            if (options.audioDump) {
                out.samples.insert(out.samples.end(), block.begin(), block.end());
            }
        }
        if (options.audioDump) {
            const std::vector<uint8_t> bytes = encodeWavFloat(out);
            std::ofstream file(*options.audioDump, std::ios::binary);
            file.write(reinterpret_cast<const char *>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
            if (!file) {
                STOK_LOG_ERROR(Player, "cannot write {}", options.audioDump->string());
                return EXIT_RUNTIME_FAILURE;
            }
            std::printf("audio dump: %llu frames to %s\n", static_cast<unsigned long long>(out.frames()), options.audioDump->string().c_str());
        }
    } else {
        AudioMixer *raw = mixer.get();
        auto output = AudioOutput::open(
            RATE, [raw](float *stereo, uint32_t frames) { raw->render({stereo, static_cast<size_t>(frames) * 2}); }, &error);
        if (output == nullptr) {
            STOK_LOG_ERROR(Player, "{}", error);
            return EXIT_RUNTIME_FAILURE;
        }
        std::printf("audio demo: playing for %.1f s (a hum orbits you, footsteps alternate left and right)\n", seconds);
        const auto start = std::chrono::steady_clock::now();
        for (;;) {
            const double t = std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
            if (t >= seconds) {
                break;
            }
            demo.update(t);
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }
        played = true;
    }

    FrameStats stats;
    mixer->reportStats(stats);
    stats.setRunValue("audioDemo", true);
    stats.setRunValue("audioDevice", played);
    const AudioStats s = mixer->stats();
    std::printf("audio: %lld events, %lld voices started, %lld stolen, %lld frames rendered, last peak %.3f\n", static_cast<long long>(s.eventsPosted),
                static_cast<long long>(s.voicesStarted), static_cast<long long>(s.voicesStolen), static_cast<long long>(s.framesRendered), s.lastPeak);
    if (options.stats && !stats.writeJson(*options.stats, &error)) {
        STOK_LOG_ERROR(Player, "{}", error);
        return EXIT_RUNTIME_FAILURE;
    }
    return EXIT_OK;
}

} // namespace stok::player
