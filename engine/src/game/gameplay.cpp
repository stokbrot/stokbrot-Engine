#include "stok/game/gameplay.hpp"

#include "stok/core/frame_stats.hpp"
#include "stok/core/localization.hpp"
#include "stok/core/log.hpp"
#include "stok/core/profile.hpp"
#include "stok/scene/components.hpp"

#include <algorithm>
#include <cstdio>

namespace stok::game {

namespace {

STOK_DEFINE_LOG_CATEGORY(GameLog, "game")

constexpr size_t SOUND_LOG_LIMIT = 64;

Entity toEntity(EntityId id) {
    return static_cast<Entity>(id);
}

EntityId toId(Entity entity) {
    return static_cast<EntityId>(entity);
}

bool isAlive(World &world, EntityId id) {
    return id != NO_ENTITY && world.valid(toEntity(id));
}

} // namespace

Gameplay::Gameplay(World &world) : world_(world) {
    // events emitted by anyone on the bus (also GameEvent published by engine code) reach the handlers
    subscription_ = world.events().subscribe<GameEvent>([this](const GameEvent &event) {
        STOK_PROFILE_ZONE("Gameplay::dispatch");
        std::vector<HandlerId> ids; // handlers may be added or removed while they run
        for (const Handler &handler : handlers_) {
            if (handler.name == event.name) {
                ids.push_back(handler.id);
            }
        }
        for (const HandlerId id : ids) {
            const auto it = std::find_if(handlers_.begin(), handlers_.end(), [&](const Handler &h) { return h.id == id; });
            if (it != handlers_.end()) {
                const std::function<void(EntityId)> function = it->function; // the vector may change inside the call
                function(event.subject);
            }
        }
        std::vector<HandlerId> anyIds;
        for (const auto &entry : anyHandlers_) {
            anyIds.push_back(entry.first);
        }
        for (const HandlerId id : anyIds) {
            const auto it = std::find_if(anyHandlers_.begin(), anyHandlers_.end(), [&](const auto &e) { return e.first == id; });
            if (it != anyHandlers_.end()) {
                const AnyHandler function = it->second;
                function(event.name, event.subject);
            }
        }
    });
}

Gameplay::~Gameplay() = default;

bool Gameplay::registerSystems() {
    return world_.addSystem(Stage::PreSimulation, "gameplay_timers", [this](World &, const StageContext &context) { tick(context.dt); });
}

void Gameplay::tick(double dt) {
    STOK_PROFILE_ZONE("Gameplay::tick");
    time_ += dt;
    for (auto it = effects_.begin(); it != effects_.end();) {
        if (it->until <= time_ || !isAlive(world_, it->entity)) {
            if (isAlive(world_, it->entity)) {
                world_.destroy(toEntity(it->entity));
                ++effectsExpired_;
            }
            it = effects_.erase(it);
        } else {
            ++it;
        }
    }
    // a timer may make or cancel timers: fire by id, one at a time, earliest first
    for (;;) {
        Timer *next = nullptr;
        for (Timer &timer : timers_) {
            if (timer.due <= time_ && (!next || timer.due < next->due)) {
                next = &timer;
            }
        }
        if (!next) {
            break;
        }
        const TimerId id = next->id;
        const std::function<void()> callback = next->callback;
        if (next->repeat) {
            next->due += std::max(next->interval, 1e-6);
        } else {
            timers_.erase(timers_.begin() + (next - timers_.data()));
        }
        ++timersFired_;
        callback();
        (void)id;
    }
}

void Gameplay::clearCallbacks() {
    timers_.clear();
    handlers_.clear();
    anyHandlers_.clear();
    behaviourHooks_ = 0; // the next module counts again
    behaviourState_.clear();
    ++epoch_;
    STOK_LOG_INFO(GameLog, "gameplay callbacks cleared (epoch {})", epoch_);
}

TimerId Gameplay::addTimer(double seconds, bool repeat, std::function<void()> callback) {
    if (!callback) {
        return 0;
    }
    Timer timer;
    timer.id = nextTimer_++;
    timer.interval = std::max(seconds, 0.0);
    timer.due = time_ + timer.interval;
    timer.repeat = repeat;
    timer.callback = std::move(callback);
    timers_.push_back(std::move(timer));
    return timers_.back().id;
}

bool Gameplay::cancelTimer(TimerId id) {
    const auto it = std::find_if(timers_.begin(), timers_.end(), [&](const Timer &t) { return t.id == id; });
    if (it == timers_.end()) {
        return false;
    }
    timers_.erase(it);
    return true;
}

HandlerId Gameplay::addHandler(std::string name, std::function<void(EntityId)> handler) {
    if (!handler) {
        return 0;
    }
    handlers_.push_back({nextHandler_++, std::move(name), std::move(handler)});
    return handlers_.back().id;
}

HandlerId Gameplay::addAnyHandler(AnyHandler handler) {
    if (!handler) {
        return 0;
    }
    anyHandlers_.emplace_back(nextAnyHandler_++, std::move(handler));
    return anyHandlers_.back().first;
}

bool Gameplay::removeHandler(HandlerId id) {
    const auto it = std::find_if(handlers_.begin(), handlers_.end(), [&](const Handler &h) { return h.id == id; });
    if (it == handlers_.end()) {
        return false;
    }
    handlers_.erase(it);
    return true;
}

void Gameplay::emit(const std::string &name, EntityId subject) {
    ++eventsEmitted_;
    world_.events().publish(GameEvent{name, subject});
}

void Gameplay::playSound(std::string_view name, const glm::vec3 &position) {
    ++sounds_;
    char stamp[32];
    std::snprintf(stamp, sizeof stamp, "@%.2f", time_);
    soundLog_.push_back(std::string(name) + stamp);
    if (soundLog_.size() > SOUND_LOG_LIMIT) {
        soundLog_.erase(soundLog_.begin());
    }
    if (sound_) {
        sound_(name, position);
    }
}

EntityId Gameplay::spawnPrefab(std::string_view source, const glm::vec3 &position) {
    STOK_PROFILE_ZONE("spawnPrefab");
    if (!prefab_) {
        STOK_LOG_WARN(GameLog, "spawnPrefab {}: no prefab backend", source);
        return NO_ENTITY;
    }
    const EntityId id = prefab_(source, position);
    prefabsSpawned_ += id != NO_ENTITY ? 1 : 0;
    return id;
}

EntityId Gameplay::spawnDecal(const glm::vec3 &position, const glm::vec3 &normal, float size) {
    STOK_PROFILE_ZONE("spawnDecal");
    const float length = glm::length(normal);
    const glm::vec3 z = length > 1e-6f ? normal / length : glm::vec3(0.0f, 1.0f, 0.0f);
    const glm::vec3 up = std::abs(z.y) > 0.9f ? glm::vec3(0.0f, 0.0f, -1.0f) : glm::vec3(0.0f, 1.0f, 0.0f);
    const glm::vec3 x0 = glm::normalize(glm::cross(up, z));
    const glm::vec3 y0 = glm::cross(z, x0);
    const float spin = static_cast<float>(decalSerial_) * 2.3999632f; // the golden angle: neighbours never look alike
    const glm::vec3 x = std::cos(spin) * x0 + std::sin(spin) * y0;
    const glm::vec3 y = glm::cross(z, x);
    const glm::quat rotation = glm::normalize(glm::quat_cast(glm::mat3(x, y, z)));

    EntityId id = NO_ENTITY;
    while (!decals_.empty() && decals_.size() >= decalLimit_) { // the oldest is reused (a destroyed one is just dropped; extra ones after a lower limit go)
        const EntityId oldest = decals_.front();
        decals_.pop_front();
        if (!isAlive(world_, oldest)) {
            continue;
        }
        if (id == NO_ENTITY && world_.registry().all_of<Decal, Transform>(toEntity(oldest))) {
            id = oldest;
            ++decalsReused_;
        } else {
            world_.destroy(toEntity(oldest));
        }
    }
    entt::registry &reg = world_.registry();
    if (id == NO_ENTITY) {
        id = spawn(world_, "decal", position);
        reg.emplace<Decal>(toEntity(id));
    }
    Transform &transform = reg.get<Transform>(toEntity(id));
    transform.position = position;
    transform.rotation = rotation;
    Decal &decal = reg.get<Decal>(toEntity(id));
    decal.size = glm::vec3(size, size, std::max(0.1f, 0.6f * size));
    decal.serial = ++decalSerial_;
    decals_.push_back(id);
    return id;
}

EntityId Gameplay::spawnEffect(std::string_view name, const glm::vec3 &position, const glm::vec3 &direction, float seconds) {
    STOK_PROFILE_ZONE("spawnEffect");
    constexpr size_t MAX_EFFECTS = 128;
    const float length = glm::length(direction);
    const glm::vec3 z = length > 1e-6f ? direction / length : glm::vec3(0.0f, 1.0f, 0.0f);
    const glm::vec3 up = std::abs(z.y) > 0.9f ? glm::vec3(0.0f, 0.0f, -1.0f) : glm::vec3(0.0f, 1.0f, 0.0f);
    const glm::vec3 x = glm::normalize(glm::cross(up, z));
    const glm::vec3 y = glm::cross(z, x);
    const glm::quat rotation = glm::normalize(glm::quat_cast(glm::mat3(x, y, z)));
    while (effects_.size() >= MAX_EFFECTS) {
        if (isAlive(world_, effects_.front().entity)) {
            world_.destroy(toEntity(effects_.front().entity));
        }
        effects_.pop_front();
    }
    const EntityId id = spawn(world_, "effect", position);
    entt::registry &reg = world_.registry();
    reg.get<Transform>(toEntity(id)).rotation = rotation;
    ParticleEmitter &emitter = reg.emplace<ParticleEmitter>(toEntity(id));
    emitter.effect = std::string(name);
    emitter.serial = ++effectSerial_;
    effects_.push_back({id, time_ + std::max(seconds, 0.0f)});
    return id;
}

void Gameplay::uiShow(std::string_view document) {
    ++uiCalls_;
    if (ui_.show) {
        ui_.show(document);
    }
}

void Gameplay::uiHide(std::string_view document) {
    ++uiCalls_;
    if (ui_.hide) {
        ui_.hide(document);
    }
}

void Gameplay::uiSetText(std::string_view document, std::string_view element, std::string_view text) {
    ++uiCalls_;
    if (ui_.setText) {
        ui_.setText(document, element, text);
    }
}

void Gameplay::uiSetValue(std::string_view document, std::string_view element, float fraction) {
    ++uiCalls_;
    if (ui_.setValue) {
        ui_.setValue(document, element, fraction);
    }
}

NavRoute Gameplay::navPath(const glm::vec3 &from, const glm::vec3 &to) const {
    ++navPaths_;
    return navPath_ ? navPath_(from, to) : NavRoute{};
}

std::optional<RayHit> Gameplay::raycast(const glm::vec3 &origin, const glm::vec3 &direction, float maxDistance, EntityId ignore) const {
    ++raycasts_;
    return raycast_ ? raycast_(origin, direction, maxDistance, ignore) : std::nullopt;
}

void Gameplay::publishStats(FrameStats &out) const {
    out.setCounter("game.timers", static_cast<int64_t>(timers_.size()));
    out.setCounter("game.handlers", static_cast<int64_t>(handlers_.size()));
    out.setCounter("game.timers_fired", timersFired_);
    out.setCounter("game.events_emitted", eventsEmitted_);
    out.setCounter("game.sounds", sounds_);
    out.setCounter("game.raycasts", raycasts_);
    out.setCounter("game.physics_calls", physicsCalls_);
    out.setCounter("game.decals", decalSerial_);
    out.setCounter("game.decals.live", static_cast<int64_t>(decals_.size()));
    out.setCounter("game.decals.reused", decalsReused_);
    out.setCounter("game.prefabs", prefabsSpawned_);
    out.setCounter("game.effects", effectSerial_);
    out.setCounter("game.effects.live", static_cast<int64_t>(effects_.size()));
    out.setCounter("game.navPaths", navPaths_);
    out.setCounter("game.ui_calls", uiCalls_);
    out.setCounter("game.system_calls", systemCalls_);
    out.setCounter("game.level_loads", levelLoads_);
    out.setCounter("game.behaviour_hooks", behaviourHooks_);
    std::string log;
    for (const std::string &entry : soundLog_) {
        log += (log.empty() ? "" : ",") + entry;
    }
    out.setRunValue("game.sound_log", log);
    out.setRunValue("game.level", level_);
}

void attachGameplay(World &world, Gameplay *gameplay) {
    auto &ctx = world.registry().ctx();
    if (Gameplay **slot = ctx.find<Gameplay *>()) {
        *slot = gameplay;
    } else {
        ctx.emplace<Gameplay *>(gameplay);
    }
}

Gameplay *gameplay(World &world) {
    Gameplay **slot = world.registry().ctx().find<Gameplay *>();
    return slot ? *slot : nullptr;
}

EntityId spawn(World &world, std::string_view name, const glm::vec3 &position) {
    const Entity entity = world.create();
    world.registry().emplace<Name>(entity, Name{std::string(name)});
    world.registry().emplace<Transform>(entity, Transform{.position = position});
    return toId(entity);
}

void destroy(World &world, EntityId entity) {
    if (isAlive(world, entity)) {
        world.destroy(toEntity(entity));
    }
}

bool alive(World &world, EntityId entity) {
    return isAlive(world, entity);
}

EntityId find(World &world, std::string_view name) {
    for (const Entity entity : world.registry().view<Name>()) {
        if (world.registry().get<Name>(entity).value == name) {
            return toId(entity);
        }
    }
    return NO_ENTITY;
}

std::string name(World &world, EntityId entity) {
    if (!isAlive(world, entity)) {
        return {};
    }
    const Name *n = world.registry().try_get<Name>(toEntity(entity));
    return n ? n->value : std::string();
}

glm::vec3 position(World &world, EntityId entity) {
    const Transform *t = isAlive(world, entity) ? world.registry().try_get<Transform>(toEntity(entity)) : nullptr;
    return t ? t->position : glm::vec3(0.0f);
}

void setPosition(World &world, EntityId entity, const glm::vec3 &position) {
    if (Transform *t = isAlive(world, entity) ? world.registry().try_get<Transform>(toEntity(entity)) : nullptr) {
        t->position = position;
    }
}

glm::quat rotation(World &world, EntityId entity) {
    const Transform *t = isAlive(world, entity) ? world.registry().try_get<Transform>(toEntity(entity)) : nullptr;
    return t ? t->rotation : glm::quat(1.0f, 0.0f, 0.0f, 0.0f);
}

void setRotation(World &world, EntityId entity, const glm::quat &rotation) {
    if (Transform *t = isAlive(world, entity) ? world.registry().try_get<Transform>(toEntity(entity)) : nullptr) {
        t->rotation = rotation;
    }
}

namespace {
AnimatorInput *animInput(World &world, EntityId entity) {
    if (!isAlive(world, entity) || !world.registry().all_of<AnimatorComponent>(toEntity(entity))) {
        return nullptr;
    }
    return &world.registry().get_or_emplace<AnimatorInput>(toEntity(entity));
}
} // namespace

void setAnimFloat(World &world, EntityId entity, std::string_view parameter, float value) {
    if (AnimatorInput *input = animInput(world, entity)) {
        input->values.emplace_back(std::string(parameter), value);
    }
}

void setAnimBool(World &world, EntityId entity, std::string_view parameter, bool value) {
    setAnimFloat(world, entity, parameter, value ? 1.0f : 0.0f);
}

void triggerAnim(World &world, EntityId entity, std::string_view trigger) {
    if (AnimatorInput *input = animInput(world, entity)) {
        input->triggers.emplace_back(trigger);
    }
}

void navMoveTo(World &world, EntityId entity, const glm::vec3 &target, float speed) {
    if (!isAlive(world, entity)) {
        return;
    }
    if (NavAgent *agent = world.registry().try_get<NavAgent>(toEntity(entity))) {
        agent->target = target;
        agent->moveRequested = true;
        agent->stopRequested = false;
        if (speed >= 0.0f) {
            agent->speed = speed;
        }
    }
}

void navStop(World &world, EntityId entity) {
    if (!isAlive(world, entity)) {
        return;
    }
    if (NavAgent *agent = world.registry().try_get<NavAgent>(toEntity(entity))) {
        agent->stopRequested = true;
        agent->moveRequested = false;
    }
}

NavRoute navPath(World &world, const glm::vec3 &from, const glm::vec3 &to) {
    Gameplay *g = gameplay(world);
    return g ? g->navPath(from, to) : NavRoute{};
}

std::optional<RayHit> raycast(World &world, const glm::vec3 &origin, const glm::vec3 &direction, float maxDistance, EntityId ignore) {
    Gameplay *g = gameplay(world);
    return g ? g->raycast(origin, direction, maxDistance, ignore) : std::nullopt;
}

namespace {
template <typename Fn> const Fn *physicsFn(World &world, Fn PhysicsBackend::*member) {
    Gameplay *g = gameplay(world);
    if (!g) {
        return nullptr;
    }
    const Fn &fn = g->physicsBackend().*member;
    return fn ? &fn : nullptr;
}
} // namespace

std::optional<CharacterInfo> characterState(World &world, EntityId entity) {
    STOK_PROFILE_ZONE("Game.Physics");
    const auto *fn = physicsFn(world, &PhysicsBackend::characterState);
    return fn ? (*fn)(entity) : std::nullopt;
}
bool moveCharacter(World &world, EntityId entity, const glm::vec3 &velocity) {
    STOK_PROFILE_ZONE("Game.Physics");
    const auto *fn = physicsFn(world, &PhysicsBackend::moveCharacter);
    return fn && (*fn)(entity, velocity);
}
void ragdoll(World &world, EntityId entity, const glm::vec3 &impulse, std::string_view config) {
    if (!isAlive(world, entity)) {
        return;
    }
    Ragdoll &component = world.registry().get_or_emplace<Ragdoll>(toEntity(entity));
    component.requested = true;
    component.endRequested = false;
    component.impulse += impulse;
    if (!config.empty()) {
        component.config = std::string(config);
    }
}
void endRagdoll(World &world, EntityId entity) {
    Ragdoll *component = isAlive(world, entity) ? world.registry().try_get<Ragdoll>(toEntity(entity)) : nullptr;
    if (component != nullptr) {
        component->requested = false;
        component->endRequested = component->active;
    }
}
void setRagdollDrive(World &world, EntityId entity, float drive) {
    if (isAlive(world, entity)) {
        world.registry().get_or_emplace<Ragdoll>(toEntity(entity)).drive = std::clamp(drive, 0.0f, 1.0f);
    }
}
bool isRagdoll(World &world, EntityId entity) {
    const Ragdoll *component = isAlive(world, entity) ? world.registry().try_get<Ragdoll>(toEntity(entity)) : nullptr;
    return component != nullptr && (component->active || component->requested);
}
glm::vec3 rootMotionDelta(World &world, EntityId entity) {
    const RootMotion *root = isAlive(world, entity) ? world.registry().try_get<RootMotion>(toEntity(entity)) : nullptr;
    return root ? root->delta : glm::vec3(0.0f);
}
float rootMotionYaw(World &world, EntityId entity) {
    const RootMotion *root = isAlive(world, entity) ? world.registry().try_get<RootMotion>(toEntity(entity)) : nullptr;
    return root ? root->yaw : 0.0f;
}
bool teleport(World &world, EntityId entity, const glm::vec3 &position) {
    STOK_PROFILE_ZONE("Game.Physics");
    const auto *fn = physicsFn(world, &PhysicsBackend::teleport);
    return fn && (*fn)(entity, position);
}
bool setVelocity(World &world, EntityId entity, const glm::vec3 &velocity) {
    STOK_PROFILE_ZONE("Game.Physics");
    const auto *fn = physicsFn(world, &PhysicsBackend::setVelocity);
    return fn && (*fn)(entity, velocity);
}
std::optional<glm::vec3> velocity(World &world, EntityId entity) {
    STOK_PROFILE_ZONE("Game.Physics");
    const auto *fn = physicsFn(world, &PhysicsBackend::velocity);
    return fn ? (*fn)(entity) : std::nullopt;
}
bool addImpulse(World &world, EntityId entity, const glm::vec3 &impulse) {
    STOK_PROFILE_ZONE("Game.Physics");
    const auto *fn = physicsFn(world, &PhysicsBackend::addImpulse);
    return fn && (*fn)(entity, impulse);
}
bool addForce(World &world, EntityId entity, const glm::vec3 &force) {
    STOK_PROFILE_ZONE("Game.Physics");
    const auto *fn = physicsFn(world, &PhysicsBackend::addForce);
    return fn && (*fn)(entity, force);
}
std::optional<QueryHit> sphereCast(World &world, const glm::vec3 &origin, float radius, const glm::vec3 &direction, float maxDistance, const PhysicsQuery &query) {
    STOK_PROFILE_ZONE("Game.Physics");
    const auto *fn = physicsFn(world, &PhysicsBackend::sphereCast);
    return fn ? (*fn)(origin, radius, direction, maxDistance, query) : std::nullopt;
}
std::vector<EntityId> overlapSphere(World &world, const glm::vec3 &center, float radius, const PhysicsQuery &query) {
    STOK_PROFILE_ZONE("Game.Physics");
    const auto *fn = physicsFn(world, &PhysicsBackend::overlapSphere);
    return fn ? (*fn)(center, radius, query) : std::vector<EntityId>{};
}
std::vector<EntityId> overlapBox(World &world, const glm::vec3 &center, const glm::vec3 &halfExtents, const glm::quat &rotation, const PhysicsQuery &query) {
    STOK_PROFILE_ZONE("Game.Physics");
    const auto *fn = physicsFn(world, &PhysicsBackend::overlapBox);
    return fn ? (*fn)(center, halfExtents, rotation, query) : std::vector<EntityId>{};
}
std::vector<QueryHit> raycastAll(World &world, const glm::vec3 &origin, const glm::vec3 &direction, float maxDistance, const PhysicsQuery &query) {
    STOK_PROFILE_ZONE("Game.Physics");
    const auto *fn = physicsFn(world, &PhysicsBackend::raycastAll);
    return fn ? (*fn)(origin, direction, maxDistance, query) : std::vector<QueryHit>{};
}

namespace {
const ActionState *actionsOf(World &world) {
    Gameplay *g = gameplay(world);
    return g ? g->actions() : nullptr;
}
} // namespace

bool actionDown(World &world, std::string_view action) {
    const ActionState *a = actionsOf(world);
    return a && a->down(action);
}

bool actionPressed(World &world, std::string_view action) {
    const ActionState *a = actionsOf(world);
    return a && a->pressed(action);
}

bool actionReleased(World &world, std::string_view action) {
    const ActionState *a = actionsOf(world);
    return a && a->released(action);
}

float actionAxis(World &world, std::string_view action) {
    const ActionState *a = actionsOf(world);
    return a ? a->value(action) : 0.0f;
}

glm::vec2 actionAxis2(World &world, std::string_view action) {
    const ActionState *a = actionsOf(world);
    if (!a) {
        return glm::vec2(0.0f);
    }
    const StickValue v = a->vec2(action);
    return {v.x, v.y};
}

void kickLook(World &world, float yaw, float pitch) {
    if (const Gameplay *g = gameplay(world)) {
        g->kickLook(yaw, pitch);
    }
}

glm::vec2 lookAngles(World &world) {
    Gameplay *g = gameplay(world);
    return g ? g->lookAngles() : glm::vec2(0.0f);
}

void playSound(World &world, std::string_view name, const glm::vec3 &position) {
    if (Gameplay *g = gameplay(world)) {
        g->playSound(name, position);
    }
}

EntityId spawnPrefab(World &world, std::string_view source, const glm::vec3 &position) {
    Gameplay *g = gameplay(world);
    return g ? g->spawnPrefab(source, position) : NO_ENTITY;
}

EntityId spawnDecal(World &world, const glm::vec3 &position, const glm::vec3 &normal, float size) {
    Gameplay *g = gameplay(world);
    return g ? g->spawnDecal(position, normal, size) : NO_ENTITY;
}

EntityId spawnEffect(World &world, std::string_view name, const glm::vec3 &position, const glm::vec3 &direction, float seconds) {
    Gameplay *g = gameplay(world);
    return g ? g->spawnEffect(name, position, direction, seconds) : NO_ENTITY;
}

void uiShow(World &world, std::string_view document) {
    if (Gameplay *g = gameplay(world)) {
        g->uiShow(document);
    }
}

void uiHide(World &world, std::string_view document) {
    if (Gameplay *g = gameplay(world)) {
        g->uiHide(document);
    }
}

void uiSetText(World &world, std::string_view document, std::string_view element, std::string_view text) {
    if (Gameplay *g = gameplay(world)) {
        g->uiSetText(document, element, text);
    }
}

std::string tr(World &world, std::string_view key, const std::vector<std::string> &args) {
    Gameplay *g = gameplay(world);
    return g && g->localization() ? g->localization()->tr(key, args) : std::string(key);
}

std::string trPlural(World &world, std::string_view key, int64_t count, const std::vector<std::string> &args) {
    Gameplay *g = gameplay(world);
    return g && g->localization() ? g->localization()->trPlural(key, count, args) : std::string(key);
}

void uiSetValue(World &world, std::string_view document, std::string_view element, float fraction) {
    if (Gameplay *g = gameplay(world)) {
        g->uiSetValue(document, element, fraction);
    }
}

std::vector<std::string> uiEvents(World &world) {
    Gameplay *g = gameplay(world);
    if (g == nullptr) {
        return {};
    }
    g->countSystemCall();
    return g->system().uiEvents ? g->system().uiEvents() : std::vector<std::string>();
}

std::string setting(World &world, std::string_view name) {
    Gameplay *g = gameplay(world);
    if (g == nullptr) {
        return {};
    }
    g->countSystemCall();
    return g->system().setting ? g->system().setting(name) : std::string();
}

bool setSetting(World &world, std::string_view name, std::string_view value) {
    Gameplay *g = gameplay(world);
    if (g == nullptr) {
        return false;
    }
    g->countSystemCall();
    return g->system().setSetting && g->system().setSetting(name, value);
}

void saveSettings(World &world) {
    if (Gameplay *g = gameplay(world)) {
        g->countSystemCall();
        if (g->system().saveSettings) {
            g->system().saveSettings();
        }
    }
}

void setMenuOpen(World &world, bool open, bool pause) {
    if (Gameplay *g = gameplay(world)) {
        g->countSystemCall();
        if (g->system().setMenuOpen) {
            g->system().setMenuOpen(open, pause);
        }
    }
}

void quitGame(World &world) {
    if (Gameplay *g = gameplay(world)) {
        g->countSystemCall();
        if (g->system().quit) {
            g->system().quit();
        }
    }
}

void beginRebind(World &world, std::string_view action) {
    if (Gameplay *g = gameplay(world)) {
        g->countSystemCall();
        if (g->system().beginRebind) {
            g->system().beginRebind(action);
        }
    }
}

bool rebinding(World &world) {
    Gameplay *g = gameplay(world);
    return g != nullptr && g->system().rebinding && g->system().rebinding();
}

std::string bindingName(World &world, std::string_view action) {
    Gameplay *g = gameplay(world);
    return g != nullptr && g->system().bindingName ? g->system().bindingName(action) : std::string();
}

void resetBindings(World &world) {
    if (Gameplay *g = gameplay(world)) {
        g->countSystemCall();
        if (g->system().resetBindings) {
            g->system().resetBindings();
        }
    }
}

bool saveGame(World &world, std::string_view slot) {
    Gameplay *g = gameplay(world);
    if (g == nullptr) {
        return false;
    }
    g->countSystemCall();
    return g->system().saveGame && g->system().saveGame(slot, g->level(), g->progress());
}

bool loadGame(World &world, std::string_view slot) {
    Gameplay *g = gameplay(world);
    if (g == nullptr) {
        return false;
    }
    g->countSystemCall();
    if (g->system().saveLevel && g->system().hasSave && g->system().hasSave(slot)) { // a save from another level: go there first
        const std::string level = g->system().saveLevel(slot);
        if ((level.find("://") != std::string::npos || level.ends_with(".scene")) && level != g->level()) {
            g->requestLevel(level, std::string(slot));
            return true;
        }
    }
    std::map<std::string, std::string> loaded;
    if (!g->system().loadGame || !g->system().loadGame(slot, &loaded)) {
        return false;
    }
    g->progress() = std::move(loaded);
    g->emit("game.loaded", NO_ENTITY);
    return true;
}

static std::string levelPath(std::string_view path) {
    return path.find("://") == std::string_view::npos ? "project://" + std::string(path) : std::string(path);
}

void loadLevel(World &world, std::string_view path) {
    if (Gameplay *g = gameplay(world)) {
        g->requestLevel(levelPath(path));
    }
}

std::string currentLevel(World &world) {
    Gameplay *g = gameplay(world);
    return g ? g->level() : std::string();
}

void setCurrentLevel(World &world, std::string_view path) {
    if (Gameplay *g = gameplay(world)) {
        g->setLevel(std::string(path));
    }
}

bool applyLevelRequest(World &world, const LevelLoader &loader) {
    Gameplay *g = gameplay(world);
    if (g == nullptr) {
        return false;
    }
    Gameplay::LevelRequest request = g->takeLevelRequest();
    if (request.path.empty()) {
        return false;
    }
    STOK_PROFILE_ZONE("Game.LoadLevel");
    if (!loader.exists || !loader.load || !loader.exists(request.path)) {
        STOK_LOG_WARN(GameLog, "level {} does not exist: staying in {}", request.path, g->level());
        return false;
    }
    std::vector<stok::Entity> all;
    for (const stok::Entity e : world.registry().view<entt::entity>()) {
        all.push_back(e);
    }
    for (const stok::Entity e : all) {
        world.destroy(e); // also the children: those that went with their parent are ignored
    }
    if (!loader.load(request.path)) {
        STOK_LOG_ERROR(GameLog, "level {} could not be loaded", request.path);
        return false;
    }
    g->setLevel(request.path);
    g->countLevelLoad();
    STOK_LOG_INFO(GameLog, "level {}", request.path);
    g->emit("level.loaded", NO_ENTITY);
    if (!request.thenLoad.empty()) {
        loadGame(world, request.thenLoad); // same level now: the plain load
    }
    return true;
}

bool hasSave(World &world, std::string_view slot) {
    Gameplay *g = gameplay(world);
    return g != nullptr && g->system().hasSave && g->system().hasSave(slot);
}

void setProgress(World &world, std::string_view key, std::string_view value) {
    if (Gameplay *g = gameplay(world)) {
        g->progress()[std::string(key)] = std::string(value);
    }
}

std::string progress(World &world, std::string_view key) {
    Gameplay *g = gameplay(world);
    if (g == nullptr) {
        return {};
    }
    const auto found = g->progress().find(std::string(key));
    return found == g->progress().end() ? std::string() : found->second;
}

HandlerId onEvent(World &world, const std::string &name, std::function<void(EntityId)> handler) {
    Gameplay *g = gameplay(world);
    return g ? g->addHandler(name, std::move(handler)) : 0;
}

void offEvent(World &world, HandlerId id) {
    if (Gameplay *g = gameplay(world)) {
        g->removeHandler(id);
    }
}

HandlerId onAnyEvent(World &world, std::function<void(std::string_view name, EntityId subject)> handler) {
    Gameplay *g = gameplay(world);
    return g ? g->addAnyHandler(std::move(handler)) : 0;
}

std::vector<uint32_t> &behaviourState(World &world, const void *key) {
    static std::vector<uint32_t> none; // without gameplay services: the behaviours still run, start flags just are not kept per world
    Gameplay *g = gameplay(world);
    return g ? g->behaviourState(key) : none;
}

void countBehaviourHooks(World &world, int hooks) {
    if (Gameplay *g = gameplay(world)) {
        g->countBehaviourHooks(hooks);
    }
}

void emit(World &world, const std::string &name, EntityId subject) {
    if (Gameplay *g = gameplay(world)) {
        g->emit(name, subject);
    }
}

TimerId after(World &world, double seconds, std::function<void()> callback) {
    Gameplay *g = gameplay(world);
    return g ? g->addTimer(seconds, false, std::move(callback)) : 0;
}

TimerId every(World &world, double seconds, std::function<void()> callback) {
    Gameplay *g = gameplay(world);
    return g ? g->addTimer(seconds, true, std::move(callback)) : 0;
}

void cancel(World &world, TimerId id) {
    if (Gameplay *g = gameplay(world)) {
        g->cancelTimer(id);
    }
}

double time(World &world) {
    const Gameplay *g = gameplay(world);
    return g ? g->time() : 0.0;
}

bool callbacksStale(World &world, uint32_t &seen) {
    const Gameplay *g = gameplay(world);
    if (!g || g->epoch() == seen) {
        return false;
    }
    seen = g->epoch();
    return true;
}

} // namespace stok::game
