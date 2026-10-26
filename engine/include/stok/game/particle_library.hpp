#pragma once

#include "stok/core/export.hpp"
#include "stok/core/vfs.hpp"
#include "stok/game/data_store.hpp"
#include "stok/scene/reflection.hpp"

#include <glm/glm.hpp>

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

// Task 11.6 (decision 097): the particle effects of a project, one `project://particles/<name>.json` each, read with the DataStore of Task 8.5 (so a
// changed file reloads while the program runs and a broken one keeps the last good data). A file looks like
//
//   { "$type": "stok.ParticleEffect", "additive": true, "rate": 0, "burst": 12, "lifetimeMin": 0.2, "lifetimeMax": 0.2, "speedMin": 3, "speedMax": 6, ... }
//
// and every field the file leaves out has the default of ParticleEffectData. The library needs no game module and no scene: it has its own registry.
// The program turns the effects into the renderer's table (Renderer::setParticleEffects) when version() changes; the order is alphabetical by name.

namespace stok {

class FrameStats;

struct ParticleEffectData {
    bool additive = false;
    float rate = 0.0f;       // particles per second while the emitter exists
    int32_t burst = 0;       // particles at once when it appears
    float lifetimeMin = 1.0f; // seconds
    float lifetimeMax = 1.0f;
    float speedMin = 1.0f;    // m/s
    float speedMax = 1.0f;
    float coneAngle = 0.5f;   // radians, half angle around local +Z
    float radius = 0.0f;      // metres, spawn ball
    float sizeStart = 0.1f;   // metres across
    float sizeEnd = 0.1f;
    glm::vec4 color0{1.0f, 1.0f, 1.0f, 1.0f}; // linear HDR rgb and opacity at birth
    glm::vec4 color1{1.0f, 1.0f, 1.0f, 0.0f}; // ... and at death
    glm::vec3 gravity{0.0f, -9.81f, 0.0f};
    float drag = 0.0f;
    float softness = 0.2f;
    float spin = 0.0f;
    float stretch = 0.0f;
};

class STOK_API ParticleLibrary {
  public:
    struct Effect {
        std::string name;
        ParticleEffectData data;
    };

    explicit ParticleLibrary(Vfs &vfs, std::string directory = "project://particles");
    ~ParticleLibrary();
    ParticleLibrary(const ParticleLibrary &) = delete;
    ParticleLibrary &operator=(const ParticleLibrary &) = delete;

    // Looks at the folder (at most once per poll interval, 0 = every call). True if the set of effects changed (version() went up).
    bool poll(bool force = false);
    void setPollInterval(int64_t milliseconds) { store_.setPollInterval(milliseconds); }

    const std::vector<Effect> &effects() const { return effects_; }
    uint64_t version() const { return version_; }
    // Index in effects() of the effect with that name, -1 if there is none.
    int find(std::string_view name) const;
    std::vector<std::pair<std::string, std::string>> errors() const { return store_.errors(); }
    void publishStats(FrameStats &out) const; // particles.effects, particles.files_errors, plus the data.* counters of the store

  private:
    TypeRegistry types_;
    DataStore store_;
    std::vector<Effect> effects_;
    uint64_t version_ = 0;
};

} // namespace stok
