#include "stok/audio/audio_mixer.hpp"

#include "stok/core/frame_stats.hpp"
#include "stok/core/log.hpp"
#include "stok/core/profile.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <format>
#include <mutex>
#include <unordered_map>

namespace stok {

STOK_DEFINE_LOG_CATEGORY(AudioLog, "audio")

namespace {

constexpr float SQRT2 = 1.41421356237f;
constexpr float QUARTER_PI = 0.78539816339f;
constexpr float MIN_PITCH = 0.01f;
constexpr float MAX_PITCH = 16.0f;

bool fail(std::string *error, const std::string &message) {
    if (error != nullptr) {
        *error = message;
    }
    return false;
}

} // namespace

struct AudioMixer::Impl {
    struct Bus {
        std::string name;
        uint32_t parent = 0; // BusId value; 0 for master
        float volume = 1.0f;
        bool muted = false;
    };
    struct SoundEntry {
        std::string name;
        std::shared_ptr<const SoundData> data;
    };
    struct EventEntry {
        SoundEventDesc desc;
        std::vector<uint32_t> sounds; // indices into `sounds`
        BusId bus;
        int lastPick = -1;
    };
    struct Voice {
        bool active = false;
        uint32_t generation = 0;
        std::shared_ptr<const SoundData> sound;
        double position = 0.0; // in source frames
        PlayParams params;
        uint64_t order = 0;
        int32_t event = -1;
        float lastLeft = 0.0f, lastRight = 0.0f;
        bool ramped = false;
        float audibility = 1.0f;
    };

    mutable std::mutex mutex;
    AudioConfig config;
    std::vector<Bus> buses;
    std::vector<SoundEntry> sounds;
    std::unordered_map<std::string, uint32_t> soundByName, busByName;
    std::vector<EventEntry> events;
    std::unordered_map<std::string, uint32_t> eventByName;
    std::vector<Voice> voices;
    AudioListener listener;
    glm::vec3 listenerRight{1.0f, 0.0f, 0.0f};
    uint64_t nextOrder = 1;
    uint64_t rng = 1;
    AudioStats stats;

    uint32_t nextU32() { // xorshift64*
        rng ^= rng >> 12;
        rng ^= rng << 25;
        rng ^= rng >> 27;
        return static_cast<uint32_t>((rng * 0x2545F4914F6CDD1DULL) >> 32);
    }
    float nextFloat() { return static_cast<float>(nextU32() >> 8) / static_cast<float>(1u << 24); } // 0..1

    float busGain(uint32_t bus) const {
        float gain = 1.0f;
        while (bus != 0) {
            const Bus &b = buses[bus - 1];
            if (b.muted) {
                return 0.0f;
            }
            gain *= b.volume;
            bus = b.parent;
        }
        return gain;
    }

    // The gains of the two ears of a voice right now
    void voiceGains(const Voice &voice, float &left, float &right) const {
        const PlayParams &p = voice.params;
        const float g = p.volume * busGain(p.bus.value);
        if (!p.spatial) {
            left = right = g;
            return;
        }
        const glm::vec3 offset = p.position - listener.position;
        const float d = glm::length(offset);
        float attenuation = 1.0f;
        if (d > p.minDistance) {
            attenuation = d >= p.maxDistance || p.maxDistance <= p.minDistance
                              ? 0.0f
                              : (p.minDistance / d) * (1.0f - (d - p.minDistance) / (p.maxDistance - p.minDistance));
        }
        const float pan = d > 1e-6f ? std::clamp(glm::dot(offset / d, listenerRight), -1.0f, 1.0f) : 0.0f;
        const float angle = (pan + 1.0f) * QUARTER_PI;
        left = g * attenuation * SQRT2 * std::cos(angle);
        right = g * attenuation * SQRT2 * std::sin(angle);
    }

    VoiceId startVoice(uint32_t soundIndex, PlayParams params, int32_t event) {
        params.volume = std::isfinite(params.volume) ? std::max(0.0f, params.volume) : 0.0f;
        params.pitch = std::isfinite(params.pitch) ? std::clamp(params.pitch, MIN_PITCH, MAX_PITCH) : 1.0f;
        params.minDistance = std::max(0.01f, params.minDistance);
        if (event >= 0 && events[static_cast<size_t>(event)].desc.maxInstances > 0) {
            const uint32_t limit = events[static_cast<size_t>(event)].desc.maxInstances;
            uint32_t live = 0;
            Voice *oldest = nullptr;
            for (Voice &v : voices) {
                if (v.active && v.event == event) {
                    ++live;
                    if (oldest == nullptr || v.order < oldest->order) {
                        oldest = &v;
                    }
                }
            }
            if (live >= limit) {
                oldest->active = false;
                oldest->sound.reset();
                ++stats.voicesStolen;
            }
        }
        Voice *slot = nullptr;
        for (Voice &v : voices) {
            if (!v.active) {
                slot = &v;
                break;
            }
        }
        if (slot == nullptr) {
            Voice *victim = nullptr; // lowest priority, then quietest, then oldest
            for (Voice &v : voices) {
                if (victim == nullptr || v.params.priority < victim->params.priority ||
                    (v.params.priority == victim->params.priority &&
                     (v.audibility < victim->audibility || (v.audibility == victim->audibility && v.order < victim->order)))) {
                    victim = &v;
                }
            }
            if (victim->params.priority > params.priority) {
                ++stats.voicesRejected;
                return {};
            }
            victim->active = false;
            victim->sound.reset();
            ++stats.voicesStolen;
            slot = victim;
        }
        slot->active = true;
        slot->generation = slot->generation + 1 == 0 ? 1 : slot->generation + 1;
        slot->sound = sounds[soundIndex].data;
        slot->position = 0.0;
        slot->params = params;
        slot->order = nextOrder++;
        slot->event = event;
        slot->ramped = false;
        float l = 0.0f, r = 0.0f;
        voiceGains(*slot, l, r);
        slot->audibility = std::max(l, r);
        ++stats.voicesStarted;
        return {static_cast<uint32_t>(slot - voices.data()), slot->generation};
    }

    Voice *find(VoiceId id) {
        if (!id.valid() || id.index >= voices.size()) {
            return nullptr;
        }
        Voice &v = voices[id.index];
        return v.active && v.generation == id.generation ? &v : nullptr;
    }

    void endVoice(Voice &v) {
        v.active = false;
        v.sound.reset();
        ++stats.voicesFinished;
    }
};

AudioMixer::AudioMixer() : impl_(std::make_unique<Impl>()) {}
AudioMixer::~AudioMixer() = default;

std::unique_ptr<AudioMixer> AudioMixer::create(const AudioConfig &config, std::string *error) {
    if (config.sampleRate < 8000 || config.sampleRate > 192000) {
        fail(error, std::format("sample rate {} is outside 8000..192000", config.sampleRate));
        return nullptr;
    }
    if (config.maxVoices < 1 || config.maxVoices > 1024) {
        fail(error, std::format("maxVoices {} is outside 1..1024", config.maxVoices));
        return nullptr;
    }
    STOK_PROFILE_ZONE("AudioMixer::create");
    std::unique_ptr<AudioMixer> mixer(new AudioMixer());
    Impl &impl = *mixer->impl_;
    impl.config = config;
    impl.voices.resize(config.maxVoices);
    impl.rng = config.seed == 0 ? 0x9E3779B97F4A7C15ULL : config.seed * 0x9E3779B97F4A7C15ULL;
    impl.buses.push_back({"master", 0, 1.0f, false});
    impl.busByName["master"] = 1;
    STOK_LOG_INFO(AudioLog, "mixer: {} Hz, {} voices", config.sampleRate, config.maxVoices);
    return mixer;
}

uint32_t AudioMixer::sampleRate() const {
    return impl_->config.sampleRate;
}

SoundId AudioMixer::addSound(std::string_view name, SoundData data, std::string *error) {
    std::lock_guard lock(impl_->mutex);
    if (name.empty() || impl_->soundByName.contains(std::string(name))) {
        fail(error, std::format("sound name '{}' is empty or already used", name));
        return {};
    }
    if ((data.channels != 1 && data.channels != 2) || data.sampleRate < 8000 || data.sampleRate > 192000 || data.frames() == 0 ||
        data.samples.size() % data.channels != 0) {
        fail(error, std::format("sound '{}' needs 1 or 2 channels, a sample rate of 8000..192000 and at least one frame", name));
        return {};
    }
    impl_->sounds.push_back({std::string(name), std::make_shared<const SoundData>(std::move(data))});
    const uint32_t id = static_cast<uint32_t>(impl_->sounds.size());
    impl_->soundByName[std::string(name)] = id;
    return {id};
}

SoundId AudioMixer::findSound(std::string_view name) const {
    std::lock_guard lock(impl_->mutex);
    const auto it = impl_->soundByName.find(std::string(name));
    return it == impl_->soundByName.end() ? SoundId{} : SoundId{it->second};
}

BusId AudioMixer::addBus(std::string_view name, BusId parent, float volume, std::string *error) {
    std::lock_guard lock(impl_->mutex);
    if (name.empty() || impl_->busByName.contains(std::string(name))) {
        fail(error, std::format("bus name '{}' is empty or already used", name));
        return {};
    }
    if (!parent.valid() || parent.value > impl_->buses.size()) {
        fail(error, std::format("bus '{}': unknown parent", name));
        return {};
    }
    if (!(volume >= 0.0f) || !std::isfinite(volume)) {
        fail(error, std::format("bus '{}': volume must be a number >= 0", name));
        return {};
    }
    impl_->buses.push_back({std::string(name), parent.value, volume, false});
    const uint32_t id = static_cast<uint32_t>(impl_->buses.size());
    impl_->busByName[std::string(name)] = id;
    return {id};
}

BusId AudioMixer::findBus(std::string_view name) const {
    std::lock_guard lock(impl_->mutex);
    const auto it = impl_->busByName.find(std::string(name));
    return it == impl_->busByName.end() ? BusId{} : BusId{it->second};
}

bool AudioMixer::setBusVolume(BusId bus, float volume) {
    std::lock_guard lock(impl_->mutex);
    if (!bus.valid() || bus.value > impl_->buses.size() || !(volume >= 0.0f) || !std::isfinite(volume)) {
        return false;
    }
    impl_->buses[bus.value - 1].volume = volume;
    return true;
}

bool AudioMixer::setBusMuted(BusId bus, bool muted) {
    std::lock_guard lock(impl_->mutex);
    if (!bus.valid() || bus.value > impl_->buses.size()) {
        return false;
    }
    impl_->buses[bus.value - 1].muted = muted;
    return true;
}

float AudioMixer::busGain(BusId bus) const {
    std::lock_guard lock(impl_->mutex);
    return bus.valid() && bus.value <= impl_->buses.size() ? impl_->busGain(bus.value) : 0.0f;
}

void AudioMixer::setListener(const AudioListener &listener) {
    std::lock_guard lock(impl_->mutex);
    impl_->listener = listener;
    const glm::vec3 right = glm::cross(listener.forward, listener.up);
    impl_->listenerRight = glm::dot(right, right) > 1e-12f ? glm::normalize(right) : glm::vec3(1.0f, 0.0f, 0.0f);
}

VoiceId AudioMixer::play(SoundId sound, const PlayParams &params) {
    std::lock_guard lock(impl_->mutex);
    if (!sound.valid() || sound.value > impl_->sounds.size() || !params.bus.valid() || params.bus.value > impl_->buses.size()) {
        return {};
    }
    return impl_->startVoice(sound.value - 1, params, -1);
}

bool AudioMixer::stop(VoiceId voice) {
    std::lock_guard lock(impl_->mutex);
    Impl::Voice *v = impl_->find(voice);
    if (v == nullptr) {
        return false;
    }
    impl_->endVoice(*v);
    return true;
}

void AudioMixer::stopAll() {
    std::lock_guard lock(impl_->mutex);
    for (Impl::Voice &v : impl_->voices) {
        if (v.active) {
            impl_->endVoice(v);
        }
    }
}

bool AudioMixer::isPlaying(VoiceId voice) const {
    std::lock_guard lock(impl_->mutex);
    return impl_->find(voice) != nullptr;
}

bool AudioMixer::setVoicePosition(VoiceId voice, const glm::vec3 &position) {
    std::lock_guard lock(impl_->mutex);
    Impl::Voice *v = impl_->find(voice);
    if (v == nullptr) {
        return false;
    }
    v->params.position = position;
    return true;
}

bool AudioMixer::setVoiceVolume(VoiceId voice, float volume) {
    std::lock_guard lock(impl_->mutex);
    Impl::Voice *v = impl_->find(voice);
    if (v == nullptr || !(volume >= 0.0f) || !std::isfinite(volume)) {
        return false;
    }
    v->params.volume = volume;
    return true;
}

bool AudioMixer::defineEvent(const SoundEventDesc &desc, std::string *error) {
    std::lock_guard lock(impl_->mutex);
    Impl &impl = *impl_;
    if (desc.name.empty() || desc.sounds.empty()) {
        return fail(error, "a sound event needs a name and at least one sound");
    }
    Impl::EventEntry entry;
    entry.desc = desc;
    for (const std::string &sound : desc.sounds) {
        const auto it = impl.soundByName.find(sound);
        if (it == impl.soundByName.end()) {
            return fail(error, std::format("event '{}': unknown sound '{}'", desc.name, sound));
        }
        entry.sounds.push_back(it->second - 1);
    }
    const auto bus = impl.busByName.find(desc.bus);
    if (bus == impl.busByName.end()) {
        return fail(error, std::format("event '{}': unknown bus '{}'", desc.name, desc.bus));
    }
    entry.bus = {bus->second};
    if (!(desc.volume >= 0.0f) || !std::isfinite(desc.volume) || !(desc.volumeVariation >= 0.0f && desc.volumeVariation <= 1.0f) ||
        !(desc.pitchVariation >= 0.0f && desc.pitchVariation <= 24.0f)) {
        return fail(error, std::format("event '{}': volume >= 0, volumeVariation 0..1 and pitchVariation 0..24 semitones are required", desc.name));
    }
    const auto existing = impl.eventByName.find(desc.name);
    if (existing != impl.eventByName.end()) {
        impl.events[existing->second] = std::move(entry);
    } else {
        impl.events.push_back(std::move(entry));
        impl.eventByName[desc.name] = static_cast<uint32_t>(impl.events.size() - 1);
    }
    return true;
}

VoiceId AudioMixer::postEvent(std::string_view name, const EventParams &params) {
    std::lock_guard lock(impl_->mutex);
    Impl &impl = *impl_;
    const auto it = impl.eventByName.find(std::string(name));
    if (it == impl.eventByName.end()) {
        return {};
    }
    Impl::EventEntry &event = impl.events[it->second];
    const SoundEventDesc &desc = event.desc;
    ++impl.stats.eventsPosted;
    const size_t count = event.sounds.size();
    const uint32_t draw = impl.nextU32(); // always one draw, so changing the sound list does not shift the variation draws
    int pick = 0;
    if (count > 1) { // never the same sound twice in a row
        uint32_t r = draw % static_cast<uint32_t>(event.lastPick >= 0 ? count - 1 : count);
        if (event.lastPick >= 0 && static_cast<int>(r) >= event.lastPick) {
            ++r;
        }
        pick = static_cast<int>(r);
    }
    event.lastPick = pick;
    const float volumeRandom = impl.nextFloat() * 2.0f - 1.0f;
    const float pitchRandom = impl.nextFloat() * 2.0f - 1.0f;
    PlayParams play;
    play.bus = event.bus;
    play.volume = std::max(0.0f, desc.volume * params.volume * (1.0f + desc.volumeVariation * volumeRandom));
    play.pitch = std::exp2(desc.pitchVariation * pitchRandom / 12.0f);
    play.loop = desc.loop;
    play.spatial = desc.spatial;
    play.position = params.position;
    play.minDistance = desc.minDistance;
    play.maxDistance = desc.maxDistance;
    play.priority = desc.priority;
    return impl.startVoice(event.sounds[static_cast<size_t>(pick)], play, static_cast<int32_t>(it->second));
}

void AudioMixer::render(std::span<float> stereo) {
    STOK_PROFILE_ZONE("AudioMixer::render");
    const auto start = std::chrono::steady_clock::now();
    std::lock_guard lock(impl_->mutex);
    Impl &impl = *impl_;
    std::fill(stereo.begin(), stereo.end(), 0.0f);
    const size_t frames = stereo.size() / 2;
    const double outputRate = impl.config.sampleRate;
    for (Impl::Voice &voice : impl.voices) {
        if (!voice.active) {
            continue;
        }
        float targetL = 0.0f, targetR = 0.0f;
        impl.voiceGains(voice, targetL, targetR);
        if (!voice.ramped) {
            voice.lastLeft = targetL;
            voice.lastRight = targetR;
            voice.ramped = true;
        }
        voice.audibility = std::max(targetL, targetR);
        const SoundData &sound = *voice.sound;
        const uint64_t length = sound.frames();
        const double step = static_cast<double>(sound.sampleRate) / outputRate * voice.params.pitch;
        const bool silent = targetL == 0.0f && targetR == 0.0f && voice.lastLeft == 0.0f && voice.lastRight == 0.0f;
        const bool stereoSource = sound.channels == 2;
        const bool spatial = voice.params.spatial;
        const auto fetch = [&](uint64_t frame, uint64_t channel) -> float {
            return frame >= length ? 0.0f : sound.samples[frame * sound.channels + (stereoSource ? channel : 0)];
        };
        bool ended = false;
        for (size_t i = 0; i < frames; ++i) {
            if (voice.position >= static_cast<double>(length)) {
                if (voice.params.loop) {
                    voice.position = std::fmod(voice.position, static_cast<double>(length));
                } else {
                    ended = true;
                    break;
                }
            }
            if (!silent) {
                const uint64_t i0 = static_cast<uint64_t>(voice.position);
                const float frac = static_cast<float>(voice.position - static_cast<double>(i0));
                uint64_t i1 = i0 + 1;
                if (i1 >= length && voice.params.loop) {
                    i1 = 0;
                }
                float a = fetch(i0, 0) * (1.0f - frac) + fetch(i1, 0) * frac;
                float b = stereoSource ? fetch(i0, 1) * (1.0f - frac) + fetch(i1, 1) * frac : a;
                if (spatial && stereoSource) {
                    a = b = 0.5f * (a + b);
                }
                const float t = static_cast<float>(i + 1) / static_cast<float>(frames);
                stereo[i * 2] += a * (voice.lastLeft + (targetL - voice.lastLeft) * t);
                stereo[i * 2 + 1] += b * (voice.lastRight + (targetR - voice.lastRight) * t);
            }
            voice.position += step;
        }
        voice.lastLeft = targetL;
        voice.lastRight = targetR;
        if (!ended && !voice.params.loop && voice.position >= static_cast<double>(length)) {
            ended = true;
        }
        if (ended) {
            impl.endVoice(voice);
        }
    }
    float peak = 0.0f;
    for (size_t i = 0; i < frames * 2; ++i) {
        const float a = std::fabs(stereo[i]);
        peak = std::max(peak, a);
        if (a > 1.0f) {
            ++impl.stats.clippedSamples;
            stereo[i] = std::clamp(stereo[i], -1.0f, 1.0f);
        }
    }
    impl.stats.framesRendered += static_cast<int64_t>(frames);
    impl.stats.lastPeak = peak;
    impl.stats.lastRenderMicros = std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now() - start).count();
}

AudioStats AudioMixer::stats() const {
    std::lock_guard lock(impl_->mutex);
    AudioStats s = impl_->stats;
    s.sounds = static_cast<int64_t>(impl_->sounds.size());
    s.buses = static_cast<int64_t>(impl_->buses.size());
    s.voices = std::count_if(impl_->voices.begin(), impl_->voices.end(), [](const Impl::Voice &v) { return v.active; });
    return s;
}

void AudioMixer::reportStats(FrameStats &frameStats) const {
    const AudioStats s = stats();
    frameStats.setCounter("audio.sounds", s.sounds);
    frameStats.setCounter("audio.buses", s.buses);
    frameStats.setCounter("audio.voices", s.voices);
    frameStats.setCounter("audio.voicesStarted", s.voicesStarted);
    frameStats.setCounter("audio.voicesFinished", s.voicesFinished);
    frameStats.setCounter("audio.voicesStolen", s.voicesStolen);
    frameStats.setCounter("audio.voicesRejected", s.voicesRejected);
    frameStats.setCounter("audio.eventsPosted", s.eventsPosted);
    frameStats.setCounter("audio.framesRendered", s.framesRendered);
    frameStats.setCounter("audio.clippedSamples", s.clippedSamples);
    frameStats.setCounter("audio.renderMicros", s.lastRenderMicros);
    frameStats.setCounter("audio.peakPermille", static_cast<int64_t>(s.lastPeak * 1000.0f));
}

} // namespace stok
