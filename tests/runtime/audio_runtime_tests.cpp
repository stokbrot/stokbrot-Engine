// Task 9.3: the audio runtime (sound table, buses by cvar, listener on the camera, footsteps by surface) and the Ogg decoder.
#include "stok/audio/sound.hpp"
#include "stok/core/cvar.hpp"
#include "stok/core/frame_stats.hpp"
#include "stok/core/vfs.hpp"
#include "stok/runtime/audio_runtime.hpp"
#include "stok/scene/components.hpp"
#include "stok/scene/transform.hpp"

#include <doctest/doctest.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

namespace {

using namespace stok;
namespace fs = std::filesystem;

struct TempDir {
    fs::path path;
    TempDir() {
        static std::atomic<int> counter{0};
        path = fs::temp_directory_path() / ("stok_audio_rt_" + std::to_string(counter++) + "_" +
                                            std::to_string(fs::file_time_type::clock::now().time_since_epoch().count()));
        fs::create_directories(path);
    }
    ~TempDir() {
        std::error_code ignored;
        fs::remove_all(path, ignored);
    }
};

void writeFile(const fs::path &path, const std::vector<uint8_t> &bytes) {
    fs::create_directories(path.parent_path());
    std::ofstream(path, std::ios::binary).write(reinterpret_cast<const char *>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
}
void writeText(const fs::path &path, const std::string &text) {
    writeFile(path, std::vector<uint8_t>(text.begin(), text.end()));
}

struct Fixture {
    TempDir dir;
    Vfs vfs;
    World world;
    std::unique_ptr<AudioRuntime> audio;
    std::string error;

    Fixture() {
        REQUIRE_MESSAGE(vfs.mountFolder("project", dir.path, 0, false, &error), error);
        writeFile(dir.path / "sounds" / "tone.wav", encodeWavFloat(makeToneSound(440.0f, 0.3f, 48000, 0.5f)));
        audio = AudioRuntime::create(world, vfs, 1, &error);
        REQUIRE_MESSAGE(audio != nullptr, error);
    }
    // Renders `seconds` and returns the peak of the left and the right channel
    std::pair<float, float> peaks(double seconds) {
        audio->keepDump(true);
        audio->renderOffline(seconds);
        std::string e;
        const fs::path out = dir.path / "dump.wav";
        REQUIRE(audio->writeDump(out.string(), &e));
        std::ifstream f(out, std::ios::binary);
        const std::vector<uint8_t> bytes((std::istreambuf_iterator<char>(f)), {});
        const auto sound = decodeWav(bytes, &e);
        REQUIRE_MESSAGE(sound.has_value(), e);
        float l = 0.0f;
        float r = 0.0f;
        for (size_t i = 0; i + 1 < sound->samples.size(); i += 2) {
            l = std::max(l, std::abs(sound->samples[i]));
            r = std::max(r, std::abs(sound->samples[i + 1]));
        }
        return {l, r};
    }
};

const char *TABLE = R"({
  "sounds": { "tone": "project://sounds/tone.wav", "missing": "project://sounds/nope.wav" },
  "events": [ { "name": "beep", "sounds": ["tone"], "bus": "sfx", "spatial": true, "maxDistance": 40 },
              { "name": "footstep.default", "sounds": ["tone"], "bus": "sfx", "spatial": true },
              { "name": "footstep.metal", "sounds": ["tone"], "bus": "sfx", "volume": 0.25, "spatial": true },
              { "name": "ghost", "sounds": ["missing"] } ],
  "footsteps": { "stride": 1.5, "runStride": 2.5 } })";

} // namespace

TEST_CASE("AudioRuntime: the sound table loads sounds and events, a broken sound drops only its events") {
    Fixture f;
    writeText(f.dir.path / "sounds" / "sounds.json", TABLE);
    REQUIRE_MESSAGE(f.audio->loadSounds("project://sounds/sounds.json", &f.error), f.error);
    CHECK(f.audio->stats().soundsLoaded == 1);
    CHECK(f.audio->stats().soundFailures == 1);
    CHECK(f.audio->stats().eventsDefined == 3); // "ghost" has no usable sound
    CHECK(f.audio->footstepStride(false) == doctest::Approx(1.5f));
    CHECK(f.audio->footstepStride(true) == doctest::Approx(2.5f));
}

TEST_CASE("AudioRuntime: a missing table is a silent project, a broken one is refused") {
    Fixture f;
    CHECK(f.audio->loadSounds("project://sounds/sounds.json", &f.error));
    CHECK(f.audio->stats().soundsLoaded == 0);
    writeText(f.dir.path / "sounds" / "bad.json", "{ not json");
    CHECK_FALSE(f.audio->loadSounds("project://sounds/bad.json", &f.error));
    CHECK_FALSE(f.error.empty());
}

TEST_CASE("AudioRuntime: play posts an event, else plays a sound, else counts an unknown name") {
    Fixture f;
    writeText(f.dir.path / "sounds" / "sounds.json", TABLE);
    REQUIRE(f.audio->loadSounds("project://sounds/sounds.json", &f.error));
    f.audio->play("beep", {0.0f, 0.0f, -2.0f});
    f.audio->play("tone", {0.0f, 0.0f, -2.0f});
    f.audio->play("nothing", {0.0f, 0.0f, -2.0f});
    CHECK(f.audio->stats().played == 2);
    CHECK(f.audio->stats().unknown == 1);
    CHECK(f.audio->mixer().stats().voicesStarted == 2);
}

TEST_CASE("AudioRuntime: footsteps pick the event of the surface and fall back to the default one") {
    Fixture f;
    writeText(f.dir.path / "sounds" / "sounds.json", TABLE);
    REQUIRE(f.audio->loadSounds("project://sounds/sounds.json", &f.error));
    f.audio->footstep("metal", {0.0f, 0.0f, -1.0f});
    f.audio->footstep("grass", {0.0f, 0.0f, -1.0f}); // no such event: the default one
    CHECK(f.audio->stats().footsteps == 2);
    CHECK(f.audio->stats().unknown == 0);
    CHECK(f.audio->mixer().stats().voicesStarted == 2);
}

TEST_CASE("AudioRuntime: the listener follows the active camera and the bus cvars set the volumes") {
    Fixture f;
    writeText(f.dir.path / "sounds" / "sounds.json", TABLE);
    REQUIRE(f.audio->loadSounds("project://sounds/sounds.json", &f.error));
    f.audio->install();
    const Entity camera = f.world.registry().create();
    f.world.registry().emplace<Transform>(camera).position = {10.0f, 0.0f, 0.0f};
    f.world.registry().emplace<CameraComponent>(camera);
    f.world.runFrame(1.0 / 60.0, 0.0);
    CHECK(f.audio->stats().listenerUpdates == 1);
    f.audio->play("beep", {12.0f, 0.0f, 0.0f}); // 2 m to the camera's right (it looks down -z)
    const auto [left, right] = f.peaks(0.1);
    CHECK(right > left * 1.5f);
    CHECK(left > 0.0f);

    CVarRegistry cvars;
    registerAudioCVars(cvars);
    registerAudioCVars(cvars); // a second call does nothing
    CHECK(readAudioVolumes(cvars).sfx == doctest::Approx(1.0f));
    std::string error;
    CHECK(cvars.setFromString("audio.volume.sfx", "0", CVarLayer::Runtime, &error));
    CHECK_FALSE(cvars.setFromString("audio.volume.sfx", "2", CVarLayer::Runtime, &error)); // out of range
    f.audio->setVolumes(readAudioVolumes(cvars));
    CHECK(f.audio->mixer().busGain(f.audio->mixer().findBus("sfx")) == 0.0f);
    CHECK(f.audio->mixer().busGain(f.audio->mixer().findBus("music")) == doctest::Approx(1.0f));
}

TEST_CASE("decodeOgg: the Kenney land sound decodes to stereo samples and garbage is refused") {
    const fs::path file = fs::path(STOK_TEST_ASSETS_DIR) / "external" / "cc0_fps_kit" / "sounds" / "land.ogg";
    std::string error;
    CHECK_FALSE(decodeOgg(std::vector<uint8_t>{'n', 'o', 'p', 'e'}, &error).has_value());
    CHECK_FALSE(error.empty());
    if (!fs::exists(file)) {
        MESSAGE("skipped: " << file.string() << " is not fetched (tools/fetch_test_assets.py)");
        return;
    }
    std::ifstream f(file, std::ios::binary);
    const std::vector<uint8_t> bytes((std::istreambuf_iterator<char>(f)), {});
    const auto sound = decodeOgg(bytes, &error);
    REQUIRE_MESSAGE(sound.has_value(), error);
    CHECK(sound->channels == 2);
    CHECK(sound->sampleRate == 44100);
    CHECK(sound->seconds() == doctest::Approx(0.06).epsilon(0.5));
    float peak = 0.0f;
    for (const float s : sound->samples) {
        peak = std::max(peak, std::abs(s));
    }
    CHECK(peak > 0.05f);
    CHECK(peak <= 1.0f);
}

TEST_CASE("AudioRuntime: a reverb zone around the listener feeds the reverb, the occlusion probe ducks the voice, the cvars apply") {
    Fixture f;
    writeText(f.dir.path / "sounds" / "sounds.json", TABLE);
    REQUIRE(f.audio->loadSounds("project://sounds/sounds.json", &f.error));
    f.audio->install();
    const Entity camera = f.world.registry().create();
    f.world.registry().emplace<Transform>(camera);
    f.world.registry().emplace<CameraComponent>(camera);
    const Entity room = f.world.registry().create();
    f.world.registry().emplace<Transform>(room);
    f.world.registry().emplace<ReverbZone>(room);
    const Entity farRoom = f.world.registry().create();
    f.world.registry().emplace<Transform>(farRoom).position = {500.0f, 0.0f, 0.0f};
    f.world.registry().emplace<ReverbZone>(farRoom);

    CVarRegistry cvars;
    registerAudioCVars(cvars);
    std::string error;
    CHECK(cvars.setFromString("audio.occlusion.rate", "60", CVarLayer::Runtime, &error));
    CHECK(cvars.setFromString("audio.doppler.scale", "0", CVarLayer::Runtime, &error));
    f.audio->setEffects(readAudioEffects(cvars));
    int probes = 0;
    f.audio->setOcclusionProbe([&](const glm::vec3 &, const glm::vec3 &) {
        ++probes;
        return true;
    });
    f.audio->play("beep", {0.0f, 0.0f, -4.0f});
    for (int i = 0; i < 10; ++i) {
        f.world.runFrame(1.0 / 60.0, 0.0);
        f.audio->renderOffline(1.0 / 60.0);
    }
    CHECK(f.audio->stats().zonesInside == 1);
    CHECK(f.audio->mixer().stats().reverbActive == 1);
    CHECK(probes > 0);
    CHECK(f.audio->stats().occlusionProbes == probes);
    CHECK(f.audio->mixer().stats().occludedVoices == 1);

    f.world.registry().get<Transform>(camera).position = {100.0f, 0.0f, 0.0f}; // out of both rooms
    f.world.runFrame(1.0 / 60.0, 0.0);
    CHECK(f.audio->stats().zonesInside == 0);
    CHECK_FALSE(cvars.setFromString("audio.occlusion.gain", "2", CVarLayer::Runtime, &error));
}
