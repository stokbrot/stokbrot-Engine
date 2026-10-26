#include "stok/game/particle_library.hpp"

#include "stok/core/frame_stats.hpp"
#include "stok/core/profile.hpp"
#include "stok/scene/data_reflection.hpp"

namespace stok {

namespace {

TypeRegistry &registered(TypeRegistry &types) {
    registerStruct<ParticleEffectData>(types, "stok.ParticleEffect")
        .field("additive", &ParticleEffectData::additive)
        .field("rate", &ParticleEffectData::rate).range(0.0, 1000000.0)
        .field("burst", &ParticleEffectData::burst).range(0.0, 100000.0)
        .field("lifetimeMin", &ParticleEffectData::lifetimeMin).range(0.01, 600.0)
        .field("lifetimeMax", &ParticleEffectData::lifetimeMax).range(0.01, 600.0)
        .field("speedMin", &ParticleEffectData::speedMin)
        .field("speedMax", &ParticleEffectData::speedMax)
        .field("coneAngle", &ParticleEffectData::coneAngle).range(0.0, 3.1416)
        .field("radius", &ParticleEffectData::radius).range(0.0, 1000.0)
        .field("sizeStart", &ParticleEffectData::sizeStart)
        .field("sizeEnd", &ParticleEffectData::sizeEnd)
        .field("color0", &ParticleEffectData::color0)
        .field("color1", &ParticleEffectData::color1)
        .field("gravity", &ParticleEffectData::gravity)
        .field("drag", &ParticleEffectData::drag).range(0.0, 100.0)
        .field("softness", &ParticleEffectData::softness).range(0.0, 100.0)
        .field("spin", &ParticleEffectData::spin)
        .field("stretch", &ParticleEffectData::stretch).range(0.0, 10.0);
    return types;
}

} // namespace

ParticleLibrary::ParticleLibrary(Vfs &vfs, std::string directory) : store_((registered(types_), types_), vfs, std::move(directory)) {}

ParticleLibrary::~ParticleLibrary() = default;

bool ParticleLibrary::poll(bool force) {
    STOK_PROFILE_ZONE("ParticleLibrary::poll");
    const size_t changed = force ? store_.scan() : store_.poll();
    if (changed == 0 && version_ != 0) {
        return false;
    }
    std::vector<Effect> next;
    for (const std::string &name : store_.names()) {
        if (const ParticleEffectData *data = store_.get<ParticleEffectData>(name)) {
            next.push_back({name, *data});
        }
    }
    const bool first = version_ == 0;
    effects_ = std::move(next);
    ++version_;
    return !first || !effects_.empty();
}

int ParticleLibrary::find(std::string_view name) const {
    for (size_t i = 0; i < effects_.size(); ++i) {
        if (effects_[i].name == name) {
            return static_cast<int>(i);
        }
    }
    return -1;
}

void ParticleLibrary::publishStats(FrameStats &out) const {
    out.setCounter("particles.effects", static_cast<int64_t>(effects_.size()));
    out.setCounter("particles.library.errors", static_cast<int64_t>(store_.errors().size()));
}

} // namespace stok
