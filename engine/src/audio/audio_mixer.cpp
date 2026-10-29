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
constexpr float TWO_PI = 6.28318530718f;

bool fail(std::string *error, const std::string &message) {
    if (error != nullptr) {
        *error = message;
    }
    return false;
}

} // namespace

float onePoleCoefficient(float cutoffHz, uint32_t sampleRate) {
    return 1.0f - std::exp(-TWO_PI * std::max(1.0f, cutoffHz) / static_cast<float>(sampleRate));
}

float dopplerRatio(const glm::vec3 &listenerPosition, const glm::vec3 &listenerVelocity, const glm::vec3 &sourcePosition,
                   const glm::vec3 &sourceVelocity, const DopplerSettings &settings) {
    if (!settings.enabled || !(settings.scale > 0.0f) || !(settings.speedOfSound > 1.0f)) {
        return 1.0f;
    }
    const glm::vec3 offset = sourcePosition - listenerPosition;
    const float d = glm::length(offset);
    if (d < 1e-4f) {
        return 1.0f;
    }
    const glm::vec3 dir = offset / d;
    const float c = settings.speedOfSound;
    const float limit = 0.9f * c;
    const float towards = std::clamp(glm::dot(listenerVelocity, dir) * settings.scale, -limit, limit); // the listener moves towards the source
    const float away = std::clamp(glm::dot(sourceVelocity, dir) * settings.scale, -limit, limit);       // the source moves away from the listener
    const float maxRatio = std::max(1.0f, settings.maxRatio);
    return std::clamp((c + towards) / (c + away), 1.0f / maxRatio, maxRatio);
}

namespace {
constexpr size_t COMB_TUNING[8] = {1116, 1188, 1277, 1356, 1422, 1491, 1557, 1617};
constexpr size_t ALLPASS_TUNING[4] = {556, 441, 341, 225};
constexpr size_t STEREO_SPREAD = 23;
} // namespace

Reverb::Reverb(uint32_t sampleRate) {
    const double scale = static_cast<double>(sampleRate) / 44100.0;
    for (size_t ear = 0; ear < 2; ++ear) {
        for (size_t i = 0; i < 8; ++i) {
            combs_[ear][i].buffer.assign(std::max<size_t>(1, static_cast<size_t>(static_cast<double>(COMB_TUNING[i] + ear * STEREO_SPREAD) * scale)), 0.0f);
        }
        for (size_t i = 0; i < 4; ++i) {
            allPasses_[ear][i].buffer.assign(std::max<size_t>(1, static_cast<size_t>(static_cast<double>(ALLPASS_TUNING[i] + ear * STEREO_SPREAD) * scale)), 0.0f);
        }
    }
    setParams({});
}

void Reverb::setParams(const ReverbParams &params) {
    feedback_ = std::clamp(params.roomSize, 0.0f, 1.0f) * 0.28f + 0.7f;
    damp_ = std::clamp(params.damping, 0.0f, 1.0f) * 0.4f;
}

void Reverb::clear() {
    for (auto &ear : combs_) {
        for (Comb &c : ear) {
            std::fill(c.buffer.begin(), c.buffer.end(), 0.0f);
            c.store = 0.0f;
        }
    }
    for (auto &ear : allPasses_) {
        for (AllPass &a : ear) {
            std::fill(a.buffer.begin(), a.buffer.end(), 0.0f);
        }
    }
}

void Reverb::process(float in, float &left, float &right) {
    const float input = in * 0.015f;
    float out[2];
    for (size_t ear = 0; ear < 2; ++ear) {
        float sum = 0.0f;
        for (Comb &c : combs_[ear]) {
            const float y = c.buffer[c.pos];
            c.store = y * (1.0f - damp_) + c.store * damp_;
            c.buffer[c.pos] = input + c.store * feedback_;
            c.pos = c.pos + 1 == c.buffer.size() ? 0 : c.pos + 1;
            sum += y;
        }
        for (AllPass &a : allPasses_[ear]) {
            const float buffered = a.buffer[a.pos];
            const float y = -sum + buffered;
            a.buffer[a.pos] = sum + buffered * 0.5f;
            a.pos = a.pos + 1 == a.buffer.size() ? 0 : a.pos + 1;
            sum = y;
        }
        out[ear] = sum * 3.0f;
    }
    left = out[0];
    right = out[1];
}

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
        float occTarget = 0.0f, occ = 0.0f; // occlusion asked for / in effect
        float dopplerLast = 1.0f;
        OnePole lowPass[2];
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
    DopplerSettings doppler;
    OcclusionSettings occlusion;
    std::unique_ptr<Reverb> reverb;
    ReverbParams reverbParams;
    float reverbSend = 0.0f, reverbSendLast = 0.0f, reverbWetLast = 0.3f;
    float reverbTail = 0.0f; // peak of the tail in the last block
    uint32_t reverbBus = 0;
    std::vector<float> reverbIn;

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
        slot->occTarget = slot->occ = 0.0f;
        slot->dopplerLast = 1.0f;
        slot->lowPass[0] = slot->lowPass[1] = OnePole{};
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
    impl.reverb = std::make_unique<Reverb>(config.sampleRate);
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

void AudioMixer::setDoppler(const DopplerSettings &settings) {
    std::lock_guard lock(impl_->mutex);
    impl_->doppler = settings;
}

void AudioMixer::setOcclusion(const OcclusionSettings &settings) {
    std::lock_guard lock(impl_->mutex);
    impl_->occlusion.cutoffHz = std::clamp(settings.cutoffHz, 20.0f, 20000.0f);
    impl_->occlusion.gain = std::clamp(settings.gain, 0.0f, 1.0f);
    impl_->occlusion.smoothSeconds = std::max(0.001f, settings.smoothSeconds);
}

void AudioMixer::setReverb(const ReverbParams &params, float send, BusId bus) {
    std::lock_guard lock(impl_->mutex);
    impl_->reverbParams = {std::clamp(params.roomSize, 0.0f, 1.0f), std::clamp(params.damping, 0.0f, 1.0f), std::clamp(params.wet, 0.0f, 1.0f)};
    impl_->reverb->setParams(impl_->reverbParams);
    impl_->reverbSend = std::isfinite(send) ? std::clamp(send, 0.0f, 1.0f) : 0.0f;
    impl_->reverbBus = bus.valid() && bus.value <= impl_->buses.size() ? bus.value : 0;
}

bool AudioMixer::setVoiceVelocity(VoiceId voice, const glm::vec3 &velocity) {
    std::lock_guard lock(impl_->mutex);
    Impl::Voice *v = impl_->find(voice);
    if (v == nullptr) {
        return false;
    }
    v->params.velocity = velocity;
    return true;
}

bool AudioMixer::setVoiceOcclusion(VoiceId voice, float occlusion) {
    std::lock_guard lock(impl_->mutex);
    Impl::Voice *v = impl_->find(voice);
    if (v == nullptr || !std::isfinite(occlusion)) {
        return false;
    }
    v->occTarget = std::clamp(occlusion, 0.0f, 1.0f);
    if (!v->ramped) {
        v->occ = v->occTarget; // a voice that has not sounded yet starts in the right state
    }
    ++impl_->stats.occlusionUpdates;
    return true;
}

std::vector<AudioMixer::SpatialVoice> AudioMixer::spatialVoices() const {
    std::lock_guard lock(impl_->mutex);
    std::vector<SpatialVoice> out;
    for (size_t i = 0; i < impl_->voices.size(); ++i) {
        const Impl::Voice &v = impl_->voices[i];
        if (v.active && v.params.spatial) {
            out.push_back({{static_cast<uint32_t>(i), v.generation}, v.params.position});
        }
    }
    return out;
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
    const bool feedReverb = impl.reverbSend > 0.0f || impl.reverbSendLast > 0.0f || impl.reverbTail > 1e-6f;
    if (feedReverb) {
        impl.reverbIn.assign(frames, 0.0f);
    }
    const float occAlpha = 1.0f - std::exp(-static_cast<float>(static_cast<double>(frames) / outputRate) / impl.occlusion.smoothSeconds);
    const float occK = onePoleCoefficient(impl.occlusion.cutoffHz, impl.config.sampleRate);
    int64_t dopplerVoices = 0, occludedVoices = 0;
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
        const SoundData &sound = *voice.sound;
        const uint64_t length = sound.frames();
        const double baseStep = static_cast<double>(sound.sampleRate) / outputRate * voice.params.pitch;
        const bool spatial = voice.params.spatial;
        float dopplerTarget = 1.0f;
        const float occFrom = voice.occ;
        float occTo = voice.occ;
        if (spatial) {
            dopplerTarget = dopplerRatio(impl.listener.position, impl.listener.velocity, voice.params.position, voice.params.velocity, impl.doppler);
            if (voice.position == 0.0) {
                voice.dopplerLast = dopplerTarget; // no glide at the start of a sound
            }
            occTo = voice.occ + (voice.occTarget - voice.occ) * occAlpha;
            if (std::fabs(dopplerTarget - 1.0f) > 0.001f) {
                ++dopplerVoices;
            }
            if (occTo > 0.01f || voice.occTarget > 0.01f) {
                ++occludedVoices;
            }
        }
        voice.audibility = std::max(targetL, targetR) * (1.0f - occTo * (1.0f - impl.occlusion.gain));
        const bool silent = targetL == 0.0f && targetR == 0.0f && voice.lastLeft == 0.0f && voice.lastRight == 0.0f;
        const bool stereoSource = sound.channels == 2;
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
                float occGain = 1.0f;
                if (spatial) { // occlusion: a one-pole low-pass and a gain, both ramped across the block
                    const float o = occFrom + (occTo - occFrom) * t;
                    const float k = 1.0f - o * (1.0f - occK);
                    a = voice.lowPass[0].process(a, k);
                    b = voice.lowPass[1].process(b, k);
                    occGain = 1.0f - o * (1.0f - impl.occlusion.gain);
                }
                const float outL = a * occGain * (voice.lastLeft + (targetL - voice.lastLeft) * t);
                const float outR = b * occGain * (voice.lastRight + (targetR - voice.lastRight) * t);
                stereo[i * 2] += outL;
                stereo[i * 2 + 1] += outR;
                if (feedReverb && spatial) {
                    impl.reverbIn[i] += 0.5f * (outL + outR);
                }
            }
            const float ratio = voice.dopplerLast + (dopplerTarget - voice.dopplerLast) * (static_cast<float>(i + 1) / static_cast<float>(frames));
            voice.position += baseStep * static_cast<double>(ratio);
        }
        voice.dopplerLast = dopplerTarget;
        voice.occ = occTo;
        voice.lastLeft = targetL;
        voice.lastRight = targetR;
        if (!ended && !voice.params.loop && voice.position >= static_cast<double>(length)) {
            ended = true;
        }
        if (ended) {
            impl.endVoice(voice);
        }
    }
    const float wetTo = impl.reverbParams.wet * impl.busGain(impl.reverbBus != 0 ? impl.reverbBus : 1);
    if (feedReverb) { // the reverb return: the send and the wet level ramp across the block
        float tail = 0.0f;
        for (size_t i = 0; i < frames; ++i) {
            const float t = static_cast<float>(i + 1) / static_cast<float>(frames);
            const float send = impl.reverbSendLast + (impl.reverbSend - impl.reverbSendLast) * t;
            const float wet = impl.reverbWetLast + (wetTo - impl.reverbWetLast) * t;
            float l = 0.0f, r = 0.0f;
            impl.reverb->process(impl.reverbIn[i] * send, l, r);
            stereo[i * 2] += l * wet;
            stereo[i * 2 + 1] += r * wet;
            tail = std::max(tail, std::max(std::fabs(l), std::fabs(r)));
        }
        impl.reverbTail = tail;
        impl.stats.reverbSamples += static_cast<int64_t>(frames);
    }
    impl.reverbWetLast = wetTo;
    impl.reverbSendLast = impl.reverbSend;
    impl.stats.reverbActive = feedReverb ? 1 : 0;
    impl.stats.dopplerVoices = dopplerVoices;
    impl.stats.occludedVoices = occludedVoices;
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
    frameStats.setCounter("audio.effects.doppler_voices", s.dopplerVoices);
    frameStats.setCounter("audio.effects.occluded_voices", s.occludedVoices);
    frameStats.setCounter("audio.effects.reverb_active", s.reverbActive);
    frameStats.setCounter("audio.effects.reverb_frames", s.reverbSamples);
    frameStats.setCounter("audio.effects.occlusion_updates", s.occlusionUpdates);
}

} // namespace stok
