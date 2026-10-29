#pragma once

#include "stok/audio/sound.hpp"
#include "stok/core/export.hpp"

#include <glm/glm.hpp>

#include <cstdint>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <vector>

// The audio mixer (Task 7.9, decision 056). It is a pure software mixer: `render()` fills a stereo buffer, so numeric tests need no device and the
// platform's AudioOutput (or an offline dump) simply asks it for blocks. Depends on `core` only.
//
// Output: interleaved stereo float at AudioConfig::sampleRate. Samples are clamped to -1..1 (clipped samples are counted).
//
// Buses: a tree of named buses under "master" (BusId{1}); a bus has a volume (>= 0) and a mute flag. A voice's gain is its own volume times the
// volumes of its bus and every parent (0 when any is muted). Changes ramp linearly over the next render block, so there are no clicks.
//
// Sounds are registered once (addSound) and played through voices. play() starts one voice; postEvent() starts the voice of a named sound event:
// a list of sounds (one picked at random, never the same twice in a row), a bus and randomised volume and pitch. Randomness comes from
// AudioConfig::seed, so a run is reproducible.
//
// 3D sounds (PlayParams::spatial): gain by distance to the listener, d <= minDistance: 1, d >= maxDistance: 0, in between
// (minDistance / d) * (1 - (d - minDistance) / (maxDistance - minDistance)); pan by the sound's offset along the listener's right vector
// (constant total power: centre = 1 on both ears, hard side = sqrt(2) on one ear). Stereo sources are mixed to mono first. A 2D sound plays
// at unity on both ears (stereo sources keep their channels). Doppler, reverb and occlusion: decision 135. Not done: HRTF.
//
// Voice limits: at most AudioConfig::maxVoices play at once. A new voice that does not fit steals the voice with the lowest priority (then the
// quietest, then the oldest) unless that one has a higher priority than the new voice, in which case the new voice is refused. A sound event
// with maxInstances > 0 first steals its own oldest voice when it has that many.
//
// Thread safety: every call locks one mutex, so the main thread may post events while the device thread renders.

namespace stok {

class FrameStats;

struct AudioConfig {
    uint32_t sampleRate = 48000;
    uint32_t maxVoices = 32;
    uint64_t seed = 1;
};

struct SoundId {
    uint32_t value = 0;
    bool valid() const { return value != 0; }
    bool operator==(const SoundId &) const = default;
};
struct BusId {
    uint32_t value = 0;
    bool valid() const { return value != 0; }
    bool operator==(const BusId &) const = default;
};
inline constexpr BusId MASTER_BUS{1};
struct VoiceId {
    uint32_t index = 0;
    uint32_t generation = 0; // 0 = no voice
    bool valid() const { return generation != 0; }
    bool operator==(const VoiceId &) const = default;
};

struct AudioListener {
    glm::vec3 position{0.0f};
    glm::vec3 forward{0.0f, 0.0f, -1.0f};
    glm::vec3 up{0.0f, 1.0f, 0.0f};
    glm::vec3 velocity{0.0f}; // metres per second, for Doppler
};

struct PlayParams {
    BusId bus = MASTER_BUS;
    float volume = 1.0f;
    float pitch = 1.0f; // playback speed ratio (2 = one octave up)
    bool loop = false;
    bool spatial = false;
    glm::vec3 position{0.0f};
    glm::vec3 velocity{0.0f}; // metres per second, for Doppler
    float minDistance = 1.0f;
    float maxDistance = 50.0f;
    int priority = 0; // higher survives voice stealing
};

// Audio spaces (Task 13.9, decision 135)
struct DopplerSettings {
    bool enabled = true;
    float scale = 1.0f;          // 0 = off, 1 = physical
    float speedOfSound = 343.0f; // m/s
    float maxRatio = 2.0f;       // the pitch factor stays within [1 / maxRatio, maxRatio]
};
// The pitch factor for a source heard by a listener: (c + listener speed towards the source) / (c + source speed away from the listener)
STOK_API float dopplerRatio(const glm::vec3 &listenerPosition, const glm::vec3 &listenerVelocity, const glm::vec3 &sourcePosition,
                            const glm::vec3 &sourceVelocity, const DopplerSettings &settings);

struct OcclusionSettings {
    float cutoffHz = 700.0f; // low-pass of a fully blocked voice
    float gain = 0.5f;       // gain of a fully blocked voice
    float smoothSeconds = 0.08f;
};

struct ReverbParams {
    float roomSize = 0.5f; // 0..1, length of the tail
    float damping = 0.5f;  // 0..1, how fast high frequencies die in the tail
    float wet = 0.3f;      // 0..1, level of the tail in the output
};

// Freeverb (8 parallel damped combs, 4 series all-passes per ear), the processing block of the reverb return. Public so it can be tested.
class STOK_API Reverb {
  public:
    explicit Reverb(uint32_t sampleRate);
    void setParams(const ReverbParams &params);
    // Mono in, stereo tail out (the wet level is applied by the caller)
    void process(float in, float &left, float &right);
    void clear();

  private:
    struct Comb {
        std::vector<float> buffer;
        size_t pos = 0;
        float store = 0.0f;
    };
    struct AllPass {
        std::vector<float> buffer;
        size_t pos = 0;
    };
    Comb combs_[2][8];
    AllPass allPasses_[2][4];
    float feedback_ = 0.84f, damp_ = 0.2f;
};

// A one-pole low-pass: y += k * (x - y); k = 1 passes everything. Public so it can be tested.
struct OnePole {
    float state = 0.0f;
    float process(float x, float k) {
        state += k * (x - state);
        return state;
    }
};
STOK_API float onePoleCoefficient(float cutoffHz, uint32_t sampleRate); // 1 - exp(-2 pi fc / fs)

struct SoundEventDesc {
    std::string name;
    std::vector<std::string> sounds; // names of registered sounds
    std::string bus = "master";
    float volume = 1.0f;
    float volumeVariation = 0.0f; // each post scales the volume by 1 +- this fraction (0..1)
    float pitchVariation = 0.0f;  // and the pitch by +- this many semitones
    bool loop = false;
    bool spatial = false;
    float minDistance = 1.0f;
    float maxDistance = 50.0f;
    int priority = 0;
    uint32_t maxInstances = 0; // 0 = unlimited
};

struct EventParams {
    glm::vec3 position{0.0f}; // for a spatial event
    float volume = 1.0f;      // extra factor
};

struct AudioStats {
    int64_t sounds = 0;
    int64_t buses = 0;
    int64_t voices = 0; // playing now
    int64_t voicesStarted = 0;
    int64_t voicesFinished = 0;
    int64_t voicesStolen = 0;
    int64_t voicesRejected = 0;
    int64_t eventsPosted = 0;
    int64_t framesRendered = 0;
    int64_t clippedSamples = 0;
    int64_t lastRenderMicros = 0;
    int64_t dopplerVoices = 0;   // voices of the last render whose pitch was shifted by more than 0.1 %
    int64_t occludedVoices = 0;  // voices of the last render with an occlusion above 0.01
    int64_t reverbActive = 0;    // 1 when the last render fed the reverb return
    int64_t reverbSamples = 0;   // frames run through the reverb in total
    int64_t occlusionUpdates = 0; // setVoiceOcclusion calls
    float lastPeak = 0.0f; // of the last render call, before clamping
};

class STOK_API AudioMixer {
  public:
    static std::unique_ptr<AudioMixer> create(const AudioConfig &config, std::string *error);
    ~AudioMixer();
    AudioMixer(const AudioMixer &) = delete;
    AudioMixer &operator=(const AudioMixer &) = delete;

    uint32_t sampleRate() const;

    SoundId addSound(std::string_view name, SoundData data, std::string *error); // 1 or 2 channels, not empty, unique name
    SoundId findSound(std::string_view name) const;

    BusId addBus(std::string_view name, BusId parent, float volume, std::string *error); // unique name, existing parent
    BusId findBus(std::string_view name) const; // "master" is always there
    bool setBusVolume(BusId bus, float volume);
    bool setBusMuted(BusId bus, bool muted);
    float busGain(BusId bus) const; // the product of the volumes up the tree, 0 when muted anywhere; 0 for an unknown bus

    void setListener(const AudioListener &listener);
    // Audio spaces (Task 13.9)
    void setDoppler(const DopplerSettings &settings);
    void setOcclusion(const OcclusionSettings &settings);
    // The reverb return: voices on spatial paths feed it with `send` (0..1, ramped), the tail goes out through `bus` (nullptr bus = master).
    void setReverb(const ReverbParams &params, float send, BusId bus = MASTER_BUS);
    bool setVoiceVelocity(VoiceId voice, const glm::vec3 &velocity);
    bool setVoiceOcclusion(VoiceId voice, float occlusion); // 0 = clear, 1 = blocked; smoothed in render()
    struct SpatialVoice {
        VoiceId id;
        glm::vec3 position{0.0f};
    };
    std::vector<SpatialVoice> spatialVoices() const; // the playing 3D voices, for occlusion probes

    VoiceId play(SoundId sound, const PlayParams &params);
    bool stop(VoiceId voice);
    void stopAll();
    bool isPlaying(VoiceId voice) const;
    bool setVoicePosition(VoiceId voice, const glm::vec3 &position);
    bool setVoiceVolume(VoiceId voice, float volume);

    bool defineEvent(const SoundEventDesc &desc, std::string *error); // sounds and bus must exist; replaces an event of the same name
    VoiceId postEvent(std::string_view name, const EventParams &params = {});

    // Mixes `stereo.size() / 2` frames (a trailing odd sample is zeroed). Callable from the device thread.
    void render(std::span<float> stereo);

    AudioStats stats() const;
    void reportStats(FrameStats &frameStats) const;

  private:
    AudioMixer();
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace stok
