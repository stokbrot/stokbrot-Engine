#pragma once

#include "stok/audio/audio_mixer.hpp"
#include "stok/core/cvar.hpp"
#include "stok/core/export.hpp"
#include "stok/core/vfs.hpp"
#include "stok/platform/audio_output.hpp"
#include "stok/scene/world.hpp"

#include <glm/glm.hpp>

#include <functional>
#include <memory>
#include <string>
#include <string_view>
#include <unordered_set>

// Audio in the player (Task 9.3, decision 069): the mixer is always there, the device only when the program opens it.
//
//   registerAudioCVars(cvars);                         // audio.volume.master / .music / .sfx / .ui (0..1, saved)
//   auto audio = AudioRuntime::create(world, vfs, seed, &error);
//   audio->loadSounds("project://sounds/sounds.json", &error); // project://sounds/sounds.json; missing file = a silent project (info), a bad one = error
//   audio->install();                                  // Presentation "audio_listener": the listener follows the active camera
//   audio->openDevice(&error);                         // real time; or, every frame: audio->setVolumes(readAudioVolumes(cvars)); audio->renderOffline(dt);
//
// Buses: "music", "sfx" and "ui" under "master" always exist (sounds.json may add more); the cvars set their volumes.
//
// sounds.json (all keys optional):
//   { "buses":   [ { "name": "ambience", "parent": "sfx", "volume": 0.8 } ],
//     "sounds":  { "shot": "project://sounds/shot.ogg", "step_a": "project://sounds/step_a.wav" },       // .wav or .ogg
//     "events":  [ { "name": "footstep.default", "sounds": ["step_a", "step_b"], "bus": "sfx", "volume": 0.7, "volumeVariation": 0.1,
//                    "pitchVariation": 0.5, "spatial": true, "minDistance": 1, "maxDistance": 30, "priority": 0, "maxInstances": 3, "loop": false } ],
//     "footsteps": { "stride": 2.2, "runStride": 3.0 } }                  // metres between two steps while walking / running
// A sound with no file or a broken one is a warning and the events that name it are dropped; the run goes on.
//
// play(name, position): a defined event of that name is posted (3D at `position`); else a sound of that name plays on "sfx" at `position`; else a
// warning, once per name. footstep(surface, position): event "footstep.<surface>", else "footstep.default".
//
// Offline (headless runs, --audio-dump): renderOffline(seconds) mixes seconds * rate frames (fractions are carried over, so a fixed dt gives a
// reproducible stream) and keeps them for writeDump when dumping.
namespace stok {

class FrameStats;

STOK_API void registerAudioCVars(CVarRegistry &registry); // once; a second call does nothing

struct AudioVolumes {
    float master = 1.0f;
    float music = 1.0f;
    float sfx = 1.0f;
    float ui = 1.0f;
};
STOK_API AudioVolumes readAudioVolumes(const CVarRegistry &registry);

// Doppler, occlusion and reverb zones (Task 13.9, decision 135): audio.doppler.enabled / .scale / .max_ratio, audio.occlusion.enabled / .rate (probes
// per second per runtime, spread over the spatial voices) / .cutoff (Hz) / .gain (0..1 of the level kept when blocked).
struct AudioEffects {
    DopplerSettings doppler;
    OcclusionSettings occlusion;
    bool occlusionEnabled = true;
    float occlusionRate = 10.0f;
};
STOK_API AudioEffects readAudioEffects(const CVarRegistry &registry);

// True when something solid is between the two points (the player wires this to a physics raycast).
using OcclusionProbe = std::function<bool(const glm::vec3 &from, const glm::vec3 &to)>;

struct AudioRuntimeStats {
    int64_t soundsLoaded = 0;
    int64_t soundFailures = 0;
    int64_t eventsDefined = 0;
    int64_t played = 0;       // play() calls that started or tried to start a voice
    int64_t unknown = 0;      // play() calls with a name that is neither an event nor a sound
    int64_t footsteps = 0;
    int64_t listenerUpdates = 0;
    int64_t offlineFrames = 0;
    int64_t zonesInside = 0;   // reverb zones with the listener in them (last update)
    int64_t occlusionProbes = 0;
};

class STOK_API AudioRuntime {
  public:
    // `world` and `vfs` must outlive the runtime. Null on failure (the reason in `error`).
    static std::unique_ptr<AudioRuntime> create(World &world, Vfs &vfs, uint64_t seed, std::string *error);
    ~AudioRuntime();
    AudioRuntime(const AudioRuntime &) = delete;
    AudioRuntime &operator=(const AudioRuntime &) = delete;

    // Reads the sound table. False only for a table that exists but cannot be used (error set); a missing file is fine.
    bool loadSounds(std::string_view path, std::string *error);
    void install(); // once

    bool openDevice(std::string *error); // real-time output; without it nothing renders unless renderOffline is called
    bool hasDevice() const { return output_ != nullptr; }

    void setVolumes(const AudioVolumes &volumes);
    void setEffects(const AudioEffects &effects);
    void setOcclusionProbe(OcclusionProbe probe) { probe_ = std::move(probe); } // none = nothing is ever occluded
    void play(std::string_view name, const glm::vec3 &position);
    void footstep(std::string_view surface, const glm::vec3 &position);
    float footstepStride(bool running) const { return running ? runStride_ : stride_; }

    void renderOffline(double seconds);
    void keepDump(bool keep) { keepDump_ = keep; }
    bool writeDump(const std::string &path, std::string *error) const; // float WAV, stereo, the mixer's rate

    AudioMixer &mixer() { return *mixer_; }
    const AudioMixer &mixer() const { return *mixer_; }
    AudioRuntimeStats stats() const { return stats_; }
    // audio.* of the mixer plus audio.runtime.* (soundsLoaded, soundFailures, events, played, unknown, footsteps, listenerUpdates, offlineFrames).
    void publishStats(FrameStats &out) const;

  private:
    AudioRuntime(World &world, Vfs &vfs);
    void updateListener(double dt);
    void updateZones(const glm::vec3 &listener);
    void probeOcclusion(const glm::vec3 &listener, double dt);

    World &world_;
    Vfs &vfs_;
    std::unique_ptr<AudioMixer> mixer_;
    std::unique_ptr<AudioOutput> output_; // after the mixer: closed first
    BusId music_, sfx_, ui_;
    std::unordered_set<std::string> events_;
    std::unordered_set<std::string> warned_;
    AudioVolumes volumes_;
    bool volumesSet_ = false;
    float stride_ = 2.2f;
    float runStride_ = 3.0f;
    double carry_ = 0.0;
    bool keepDump_ = false;
    SoundData dump_;
    bool installed_ = false;
    AudioEffects effects_;
    OcclusionProbe probe_;
    glm::vec3 lastListener_{0.0f};
    bool haveListener_ = false;
    double probeCarry_ = 0.0;
    size_t probeCursor_ = 0;
    AudioRuntimeStats stats_;
};

} // namespace stok
