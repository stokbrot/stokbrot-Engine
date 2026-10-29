#include "stok/runtime/audio_runtime.hpp"

#include "stok/core/frame_stats.hpp"
#include "stok/core/log.hpp"
#include "stok/core/profile.hpp"
#include "stok/scene/components.hpp"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <cmath>
#include <format>
#include <fstream>

STOK_DEFINE_LOG_CATEGORY(AudioGlue, "audio.runtime")

namespace stok {

namespace {

using nlohmann::json;

CVarValidator unitRange() {
    return [](const CVarValue &value) -> std::string {
        const double v = std::get<double>(value);
        return (v >= 0.0 && v <= 1.0) ? std::string() : "must be between 0 and 1";
    };
}

float cvarFloat(const CVarRegistry &registry, const char *name) {
    return static_cast<float>(std::get<double>(registry.info(name)->value));
}

bool hasSuffix(std::string_view text, std::string_view suffix) {
    return text.size() >= suffix.size() && std::equal(suffix.rbegin(), suffix.rend(), text.rbegin(), [](char a, char b) {
               return std::tolower(static_cast<unsigned char>(a)) == std::tolower(static_cast<unsigned char>(b));
           });
}

} // namespace

void registerAudioCVars(CVarRegistry &registry) {
    if (registry.exists("audio.volume.master")) {
        return;
    }
    registry.add<double>("audio.volume.master", 1.0, "Master volume, 0..1 (Task 9.3)", CVAR_SAVED, unitRange());
    registry.add<double>("audio.volume.music", 1.0, "Music bus volume, 0..1", CVAR_SAVED, unitRange());
    registry.add<double>("audio.volume.sfx", 1.0, "Sound effects bus volume, 0..1", CVAR_SAVED, unitRange());
    registry.add<double>("audio.volume.ui", 1.0, "Interface sounds bus volume, 0..1", CVAR_SAVED, unitRange());
    registry.add<bool>("audio.doppler.enabled", true, "Doppler pitch shift of moving 3D sounds (Task 13.9)");
    registry.add<double>("audio.doppler.scale", 1.0, "Multiplies the velocities used for Doppler (0 = off, 2 = exaggerated)");
    registry.add<double>("audio.doppler.max_ratio", 2.0, "Largest pitch factor Doppler may apply (and its inverse)");
    registry.add<bool>("audio.occlusion.enabled", true, "Low-pass and duck 3D sounds with a solid between them and the listener");
    registry.add<double>("audio.occlusion.rate", 10.0, "Occlusion raycasts per second (spread over the 3D voices)");
    registry.add<double>("audio.occlusion.cutoff", 700.0, "Low-pass cutoff in Hz of a fully occluded sound");
    registry.add<double>("audio.occlusion.gain", 0.5, "Level kept by a fully occluded sound, 0..1", CVAR_NONE, unitRange());
}

AudioEffects readAudioEffects(const CVarRegistry &registry) {
    AudioEffects e;
    e.doppler.enabled = std::get<bool>(registry.info("audio.doppler.enabled")->value);
    e.doppler.scale = cvarFloat(registry, "audio.doppler.scale");
    e.doppler.maxRatio = cvarFloat(registry, "audio.doppler.max_ratio");
    e.occlusionEnabled = std::get<bool>(registry.info("audio.occlusion.enabled")->value);
    e.occlusionRate = cvarFloat(registry, "audio.occlusion.rate");
    e.occlusion.cutoffHz = cvarFloat(registry, "audio.occlusion.cutoff");
    e.occlusion.gain = cvarFloat(registry, "audio.occlusion.gain");
    return e;
}

AudioVolumes readAudioVolumes(const CVarRegistry &registry) {
    return {cvarFloat(registry, "audio.volume.master"), cvarFloat(registry, "audio.volume.music"), cvarFloat(registry, "audio.volume.sfx"),
            cvarFloat(registry, "audio.volume.ui")};
}

AudioRuntime::AudioRuntime(World &world, Vfs &vfs) : world_(world), vfs_(vfs) {}

AudioRuntime::~AudioRuntime() {
    output_.reset(); // the device thread calls the mixer
}

std::unique_ptr<AudioRuntime> AudioRuntime::create(World &world, Vfs &vfs, uint64_t seed, std::string *error) {
    std::unique_ptr<AudioRuntime> runtime(new AudioRuntime(world, vfs));
    runtime->mixer_ = AudioMixer::create({.sampleRate = 48000, .maxVoices = 32, .seed = seed == 0 ? 1 : seed}, error);
    if (!runtime->mixer_) {
        return nullptr;
    }
    runtime->music_ = runtime->mixer_->addBus("music", MASTER_BUS, 1.0f, error);
    runtime->sfx_ = runtime->mixer_->addBus("sfx", MASTER_BUS, 1.0f, error);
    runtime->ui_ = runtime->mixer_->addBus("ui", MASTER_BUS, 1.0f, error);
    if (!runtime->music_.valid() || !runtime->sfx_.valid() || !runtime->ui_.valid()) {
        return nullptr;
    }
    return runtime;
}

bool AudioRuntime::loadSounds(std::string_view path, std::string *error) {
    STOK_PROFILE_ZONE("AudioRuntime::loadSounds");
    std::string readError;
    const auto text = vfs_.readText(path, &readError);
    if (!text) {
        STOK_LOG_INFO(AudioGlue, "no sound table at {} ({}): the project is silent", path, readError);
        return true;
    }
    const json root = json::parse(text->begin(), text->end(), nullptr, false);
    if (!root.is_object()) {
        if (error) {
            *error = std::format("{}: not a JSON object", path);
        }
        return false;
    }
    try {
        std::string addError;
        if (root.contains("buses")) {
            for (const json &node : root.at("buses")) {
                const std::string name = node.at("name").get<std::string>();
                const BusId parent = mixer_->findBus(node.value("parent", std::string("master")));
                if (!parent.valid() || !mixer_->addBus(name, parent, node.value("volume", 1.0f), &addError).valid()) {
                    STOK_LOG_WARN(AudioGlue, "{}: bus '{}': {}", path, name, parent.valid() ? addError : "unknown parent");
                }
            }
        }
        if (root.contains("sounds")) {
            for (const auto &[name, file] : root.at("sounds").items()) {
                const std::string filePath = file.get<std::string>();
                std::string fileError;
                const auto bytes = vfs_.readFile(filePath, &fileError);
                std::optional<SoundData> data;
                if (bytes) {
                    data = hasSuffix(filePath, ".ogg") ? decodeOgg(*bytes, &fileError) : decodeWav(*bytes, &fileError);
                }
                if (!data || !mixer_->addSound(name, std::move(*data), &fileError).valid()) {
                    STOK_LOG_WARN(AudioGlue, "{}: sound '{}' ({}): {}", path, name, filePath, fileError);
                    ++stats_.soundFailures;
                    continue;
                }
                ++stats_.soundsLoaded;
            }
        }
        if (root.contains("events")) {
            for (const json &node : root.at("events")) {
                SoundEventDesc desc;
                desc.name = node.at("name").get<std::string>();
                for (const json &sound : node.at("sounds")) {
                    const std::string soundName = sound.get<std::string>();
                    if (mixer_->findSound(soundName).valid()) {
                        desc.sounds.push_back(soundName);
                    }
                }
                desc.bus = node.value("bus", std::string("sfx"));
                desc.volume = node.value("volume", 1.0f);
                desc.volumeVariation = node.value("volumeVariation", 0.0f);
                desc.pitchVariation = node.value("pitchVariation", 0.0f);
                desc.loop = node.value("loop", false);
                desc.spatial = node.value("spatial", false);
                desc.minDistance = node.value("minDistance", 1.0f);
                desc.maxDistance = node.value("maxDistance", 50.0f);
                desc.priority = node.value("priority", 0);
                desc.maxInstances = node.value("maxInstances", 0u);
                if (desc.sounds.empty()) {
                    STOK_LOG_WARN(AudioGlue, "{}: event '{}' has no usable sound and is dropped", path, desc.name);
                } else if (!mixer_->defineEvent(desc, &addError)) {
                    STOK_LOG_WARN(AudioGlue, "{}: event '{}': {}", path, desc.name, addError);
                } else {
                    events_.insert(desc.name);
                    ++stats_.eventsDefined;
                }
            }
        }
        if (root.contains("footsteps")) {
            stride_ = std::max(0.2f, root.at("footsteps").value("stride", stride_));
            runStride_ = std::max(0.2f, root.at("footsteps").value("runStride", runStride_));
        }
    } catch (const json::exception &e) {
        if (error) {
            *error = std::format("{}: {}", path, e.what());
        }
        return false;
    }
    STOK_LOG_INFO(AudioGlue, "{}: {} sound(s), {} event(s), {} failure(s)", path, stats_.soundsLoaded, stats_.eventsDefined, stats_.soundFailures);
    return true;
}

void AudioRuntime::install() {
    if (installed_) {
        return;
    }
    installed_ = true;
    world_.addSystem(Stage::Presentation, "audio_listener", [this](World &, const StageContext &ctx) { updateListener(ctx.dt); });
}

void AudioRuntime::updateListener(double dt) {
    entt::registry &registry = world_.registry();
    for (auto [entity, camera, transform] : registry.view<CameraComponent, Transform>().each()) {
        if (!camera.active) {
            continue;
        }
        STOK_PROFILE_ZONE("AudioRuntime::updateListener");
        AudioListener listener;
        listener.position = transform.position;
        listener.forward = transform.rotation * glm::vec3(0.0f, 0.0f, -1.0f);
        listener.up = transform.rotation * glm::vec3(0.0f, 1.0f, 0.0f);
        if (haveListener_ && dt > 1e-6) { // the velocity for Doppler; a teleport (over 100 m/s) is not a speed
            const glm::vec3 v = (transform.position - lastListener_) / static_cast<float>(dt);
            listener.velocity = glm::length(v) < 100.0f ? v : glm::vec3(0.0f);
        }
        lastListener_ = transform.position;
        haveListener_ = true;
        mixer_->setListener(listener);
        ++stats_.listenerUpdates;
        updateZones(transform.position);
        probeOcclusion(transform.position, dt);
        return;
    }
}

void AudioRuntime::updateZones(const glm::vec3 &listener) {
    STOK_PROFILE_ZONE("AudioRuntime::updateZones");
    float best = 0.0f;
    ReverbZone zone;
    int64_t inside = 0;
    for (auto [entity, z, transform] : world_.registry().view<ReverbZone, Transform>().each()) {
        const glm::vec3 local = glm::inverse(transform.rotation) * (listener - transform.position);
        const glm::vec3 half = 0.5f * z.size * transform.scale;
        float depth; // metres inside the surface (negative outside)
        if (z.sphere) {
            depth = std::min({half.x, half.y, half.z}) - glm::length(local);
        } else {
            depth = std::min({half.x - std::fabs(local.x), half.y - std::fabs(local.y), half.z - std::fabs(local.z)});
        }
        if (depth < 0.0f) {
            continue;
        }
        ++inside;
        const float weight = z.blendDistance > 1e-4f ? std::clamp(depth / z.blendDistance, 0.0f, 1.0f) : 1.0f;
        const float send = weight * z.send;
        if (send >= best) {
            best = send;
            zone = z;
        }
    }
    stats_.zonesInside = inside;
    mixer_->setReverb({zone.roomSize, zone.damping, zone.wet}, best);
}

void AudioRuntime::probeOcclusion(const glm::vec3 &listener, double dt) {
    if (!probe_ || !effects_.occlusionEnabled || !(effects_.occlusionRate > 0.0f)) {
        return;
    }
    STOK_PROFILE_ZONE("AudioRuntime::probeOcclusion");
    probeCarry_ = std::min(probeCarry_ + dt * effects_.occlusionRate, 64.0);
    const auto voices = mixer_->spatialVoices();
    if (voices.empty()) {
        return;
    }
    while (probeCarry_ >= 1.0) {
        probeCarry_ -= 1.0;
        const auto &voice = voices[probeCursor_++ % voices.size()];
        const bool blocked = probe_(listener, voice.position);
        mixer_->setVoiceOcclusion(voice.id, blocked ? 1.0f : 0.0f);
        ++stats_.occlusionProbes;
    }
}

bool AudioRuntime::openDevice(std::string *error) {
    AudioMixer *mixer = mixer_.get();
    output_ = AudioOutput::open(
        mixer_->sampleRate(), [mixer](float *stereo, uint32_t frames) { mixer->render({stereo, static_cast<size_t>(frames) * 2}); }, error);
    return output_ != nullptr;
}

void AudioRuntime::setVolumes(const AudioVolumes &volumes) {
    if (volumesSet_ && volumes.master == volumes_.master && volumes.music == volumes_.music && volumes.sfx == volumes_.sfx &&
        volumes.ui == volumes_.ui) {
        return;
    }
    volumes_ = volumes;
    volumesSet_ = true;
    mixer_->setBusVolume(MASTER_BUS, volumes.master);
    mixer_->setBusVolume(music_, volumes.music);
    mixer_->setBusVolume(sfx_, volumes.sfx);
    mixer_->setBusVolume(ui_, volumes.ui);
}

void AudioRuntime::setEffects(const AudioEffects &effects) {
    effects_ = effects;
    mixer_->setDoppler(effects.doppler);
    mixer_->setOcclusion(effects.occlusion);
}

void AudioRuntime::play(std::string_view name, const glm::vec3 &position) {
    STOK_PROFILE_ZONE("AudioRuntime::play");
    ++stats_.played;
    if (events_.contains(std::string(name))) {
        mixer_->postEvent(name, {.position = position});
        return;
    }
    if (const SoundId sound = mixer_->findSound(name); sound.valid()) {
        PlayParams params;
        params.bus = sfx_;
        params.spatial = true;
        params.position = position;
        mixer_->play(sound, params);
        return;
    }
    --stats_.played;
    ++stats_.unknown;
    if (warned_.insert(std::string(name)).second) {
        STOK_LOG_WARN(AudioGlue, "sound '{}' is neither a sound event nor a sound of the table", name);
    }
}

void AudioRuntime::footstep(std::string_view surface, const glm::vec3 &position) {
    ++stats_.footsteps;
    const std::string specific = "footstep." + std::string(surface);
    play(events_.contains(specific) ? std::string_view(specific) : std::string_view("footstep.default"), position);
}

void AudioRuntime::renderOffline(double seconds) {
    STOK_PROFILE_ZONE("AudioRuntime::renderOffline");
    carry_ += seconds * mixer_->sampleRate();
    const auto frames = static_cast<uint64_t>(carry_);
    carry_ -= static_cast<double>(frames);
    if (frames == 0) {
        return;
    }
    std::vector<float> block(frames * 2);
    mixer_->render(block);
    stats_.offlineFrames += static_cast<int64_t>(frames);
    if (keepDump_) {
        dump_.sampleRate = mixer_->sampleRate();
        dump_.channels = 2;
        dump_.samples.insert(dump_.samples.end(), block.begin(), block.end());
    }
}

bool AudioRuntime::writeDump(const std::string &path, std::string *error) const {
    SoundData out = dump_;
    out.sampleRate = mixer_->sampleRate();
    out.channels = 2;
    const std::vector<uint8_t> bytes = encodeWavFloat(out);
    std::ofstream file(path, std::ios::binary);
    file.write(reinterpret_cast<const char *>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
    if (!file) {
        if (error) {
            *error = "cannot write " + path;
        }
        return false;
    }
    return true;
}

void AudioRuntime::publishStats(FrameStats &out) const {
    mixer_->reportStats(out);
    out.setCounter("audio.runtime.soundsLoaded", stats_.soundsLoaded);
    out.setCounter("audio.runtime.soundFailures", stats_.soundFailures);
    out.setCounter("audio.runtime.events", stats_.eventsDefined);
    out.setCounter("audio.runtime.played", stats_.played);
    out.setCounter("audio.runtime.unknown", stats_.unknown);
    out.setCounter("audio.runtime.footsteps", stats_.footsteps);
    out.setCounter("audio.runtime.listenerUpdates", stats_.listenerUpdates);
    out.setCounter("audio.runtime.offlineFrames", stats_.offlineFrames);
    out.setCounter("audio.effects.zones_inside", stats_.zonesInside);
    out.setCounter("audio.effects.occlusion_probes", stats_.occlusionProbes);
}

} // namespace stok
