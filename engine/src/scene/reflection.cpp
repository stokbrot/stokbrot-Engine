#include "stok/scene/reflection.hpp"

#include "scene/scene_log.hpp"
#include "stok/core/frame_stats.hpp"
#include "stok/core/profile.hpp"
#include "stok/scene/components.hpp"
#include "stok/scene/data_reflection.hpp"
#include "stok/scene/prefab.hpp"

#include <algorithm>

namespace stok {

const char *fieldTypeName(FieldType type) {
    switch (type) {
    case FieldType::Bool:
        return "bool";
    case FieldType::Int:
        return "int";
    case FieldType::Float:
        return "float";
    case FieldType::Vec3:
        return "vec3";
    case FieldType::Quat:
        return "quat";
    case FieldType::Color:
        return "color";
    case FieldType::String:
        return "string";
    case FieldType::Guid:
        return "guid";
    case FieldType::EntityRef:
        return "entity";
    case FieldType::Enum:
        return "enum";
    case FieldType::Count_:
        break;
    }
    return "invalid";
}

const FieldInfo *ComponentInfo::findField(std::string_view fieldName) const {
    for (const FieldInfo &f : fields) {
        if (f.name == fieldName) {
            return &f;
        }
    }
    return nullptr;
}

TypeRegistry::TypeRegistry() = default;
TypeRegistry::~TypeRegistry() = default;

bool TypeRegistry::removeComponent(std::string_view name) {
    for (auto it = components_.begin(); it != components_.end(); ++it) {
        if ((*it)->name == name) {
            components_.erase(it);
            return true;
        }
    }
    return false;
}

ComponentInfo *TypeRegistry::addComponent(std::string_view name) {
    if (name.empty()) {
        addError("a component needs a name");
        return nullptr;
    }
    if (find(name)) {
        addError("component '" + std::string(name) + "' is already registered");
        return nullptr;
    }
    components_.push_back(std::make_unique<ComponentInfo>());
    components_.back()->name = std::string(name);
    return components_.back().get();
}

DataTypeInfo *TypeRegistry::addStruct(std::string_view name) {
    if (name.empty()) {
        addError("a data struct needs a name");
        return nullptr;
    }
    if (findStruct(name)) {
        addError("data struct '" + std::string(name) + "' is already registered");
        return nullptr;
    }
    structs_.push_back(std::make_unique<DataTypeInfo>());
    structs_.back()->name = std::string(name);
    return structs_.back().get();
}

const DataTypeInfo *TypeRegistry::findStruct(std::string_view name) const {
    for (const auto &s : structs_) {
        if (s->name == name) {
            return s.get();
        }
    }
    return nullptr;
}

std::vector<const DataTypeInfo *> TypeRegistry::structs() const {
    std::vector<const DataTypeInfo *> list;
    for (const auto &s : structs_) {
        list.push_back(s.get());
    }
    return list;
}

bool TypeRegistry::removeStruct(std::string_view name) {
    for (auto it = structs_.begin(); it != structs_.end(); ++it) {
        if ((*it)->name == name) {
            structs_.erase(it);
            return true;
        }
    }
    return false;
}

void TypeRegistry::addError(std::string text) {
    STOK_LOG_ERROR(Scene, "reflection: {}", text);
    errors_.push_back(std::move(text));
}

const ComponentInfo *TypeRegistry::find(std::string_view name) const {
    for (const auto &c : components_) {
        if (c->name == name) {
            return c.get();
        }
    }
    return nullptr;
}

std::vector<const ComponentInfo *> TypeRegistry::components() const {
    std::vector<const ComponentInfo *> list;
    for (const auto &c : components_) {
        list.push_back(c.get());
    }
    return list;
}

namespace {

bool fail(std::string *error, std::string text) {
    if (error) {
        *error = std::move(text);
    }
    return false;
}

// The component and the field, or false and a message.
bool lookup(const TypeRegistry &registry, std::string_view component, std::string_view field,
            const ComponentInfo **info, const FieldInfo **fieldInfo, std::string *error) {
    *info = registry.find(component);
    if (!*info) {
        return fail(error, "unknown component '" + std::string(component) + "'");
    }
    *fieldInfo = (*info)->findField(field);
    if (!*fieldInfo) {
        return fail(error, "component '" + std::string(component) + "' has no field '" +
                               std::string(field) + "'");
    }
    return true;
}

} // namespace

std::optional<FieldValue> TypeRegistry::getField(const entt::registry &registry, Entity entity,
                                                 std::string_view component, std::string_view field,
                                                 std::string *error) const {
    const ComponentInfo *info = nullptr;
    const FieldInfo *fieldInfo = nullptr;
    if (!lookup(*this, component, field, &info, &fieldInfo, error)) {
        return std::nullopt;
    }
    if (!registry.valid(entity)) {
        fail(error, "the entity is not alive");
        return std::nullopt;
    }
    const void *data = info->getConst(registry, entity);
    if (!data) {
        fail(error, "the entity has no '" + std::string(component) + "'");
        return std::nullopt;
    }
    return fieldInfo->get(data);
}

bool TypeRegistry::setField(entt::registry &registry, Entity entity, std::string_view component,
                            std::string_view field, const FieldValue &value,
                            std::string *error) const {
    const ComponentInfo *info = nullptr;
    const FieldInfo *f = nullptr;
    if (!lookup(*this, component, field, &info, &f, error)) {
        return false;
    }
    const std::string where = "'" + std::string(component) + "." + std::string(field) + "': ";
    if (!registry.valid(entity)) {
        return fail(error, where + "the entity is not alive");
    }
    if (f->readOnly) {
        return fail(error, where + "the field is read-only");
    }
    void *data = info->get(registry, entity);
    if (!data) {
        return fail(error, where + "the entity has no '" + std::string(component) + "'");
    }
    std::string reason;
    if (!validate(*f, value, &reason)) {
        return fail(error, where + reason);
    }
    if (!f->set(data, value, &reason)) {
        return fail(error, where + reason);
    }
    return true;
}

bool TypeRegistry::validate(const FieldInfo &field, const FieldValue &value, std::string *error) {
    if (field.type == FieldType::Int || field.type == FieldType::Float ||
        field.type == FieldType::Enum) {
        const bool numeric =
            std::holds_alternative<int64_t>(value) || std::holds_alternative<float>(value);
        const double number =
            std::holds_alternative<int64_t>(value) ? static_cast<double>(std::get<int64_t>(value))
            : std::holds_alternative<float>(value) ? static_cast<double>(std::get<float>(value))
                                                   : 0.0;
        if (numeric && ((field.min && number < *field.min) || (field.max && number > *field.max))) {
            return fail(error, "the value is outside the range");
        }
        if (field.type == FieldType::Enum && std::holds_alternative<int64_t>(value) &&
            !field.enumNames.empty()) {
            const int64_t index = std::get<int64_t>(value);
            if (index < 0 || index >= static_cast<int64_t>(field.enumNames.size())) {
                return fail(error, "the enum index is outside the names");
            }
        }
    }
    return true;
}

void TypeRegistry::publishStats(FrameStats &out) const {
    int64_t fields = 0;
    for (const auto &c : components_) {
        fields += static_cast<int64_t>(c->fields.size());
    }
    out.setCounter("scene.reflection.components", static_cast<int64_t>(components_.size()));
    out.setCounter("scene.reflection.fields", fields);
    out.setCounter("scene.reflection.refused", static_cast<int64_t>(errors_.size()));
    out.setCounter("scene.reflection.structs", static_cast<int64_t>(structs_.size()));
    publishDataReflectionStats(out);
}

void registerBuiltinComponents(TypeRegistry &registry) {
    STOK_PROFILE_ZONE("registerBuiltinComponents");
    registry.registerComponent<Name>("Name").field("value", &Name::value).displayName("Name");
    registry.registerComponent<IdComponent>("Id")
        .field("guid", &IdComponent::guid)
        .displayName("GUID")
        .readOnly()
        .tooltip("Stable identity across save and load");
    registry.registerComponent<Transform>("Transform")
        .field("position", &Transform::position)
        .step(0.1)
        .field("rotation", &Transform::rotation)
        .tooltip("Unit quaternion (x, y, z, w)")
        .field("scale", &Transform::scale)
        .step(0.1);
    registry.registerComponent<MeshRenderer>("MeshRenderer")
        .field("model", &MeshRenderer::model)
        .assetType("model")
        .field("material", &MeshRenderer::material)
        .assetType("material")
        .tooltip("Replaces the model's own materials (empty = keep them); drop a material from the Asset Browser on the entity")
        .field("castsShadow", &MeshRenderer::castsShadow)
        .field("shadowOnly", &MeshRenderer::shadowOnly)
        .tooltip("Casts a shadow but is not drawn in the colour pass")
        .field("ownerOnly", &MeshRenderer::ownerOnly)
        .tooltip("Only the owner's (first-person) view sees it")
        .field("hiddenFromOwner", &MeshRenderer::hiddenFromOwner)
        .tooltip("Everybody but the owner sees it")
        .field("owner", &MeshRenderer::owner)
        .range(0, 1000000)
        .tooltip("The camera owner id that ownerOnly and hiddenFromOwner refer to (0 = nobody)")
        .field("lightmap", &MeshRenderer::lightmap)
        .range(-1, 65535)
        .readOnly()
        .tooltip("Baked lightmap index set by the lightmap baker (-1 = none); shown, not editable "
                 "(decision 107)")
        .field("lightmapScaleOffset", &MeshRenderer::lightmapScaleOffset)
        .readOnly()
        .tooltip("Scale (xy) and offset (zw) of the model's lightmap UVs inside its lightmap, set "
                 "by the baker");
    registry.registerComponent<CameraComponent>("Camera")
        .field("fovY", &CameraComponent::fovY)
        .range(0.01, 3.1)
        .step(0.01)
        .tooltip("Vertical field of view, radians")
        .field("nearPlane", &CameraComponent::nearPlane)
        .range(0.001, 1000.0)
        .field("farPlane", &CameraComponent::farPlane)
        .range(0.01, 100000.0)
        .field("active", &CameraComponent::active)
        .field("owner", &CameraComponent::owner)
        .range(0, 1000000)
        .tooltip("Owner id of this view: the first-person arms and body of that owner")
        .field("viewModelFovY", &CameraComponent::viewModelFovY)
        .range(0.0, 3.1)
        .step(0.01)
        .tooltip("Field of view of the view-model pass, radians (0 = fovY)")
        .field("focusDistance", &CameraComponent::focusDistance)
        .range(0.1, 10000.0)
        .tooltip("Depth of field (render.dof): distance of the sharp plane, metres")
        .field("focalLength", &CameraComponent::focalLength)
        .range(0.01, 0.5)
        .step(0.005)
        .tooltip("Depth of field: lens focal length, metres (0.05 = 50 mm)")
        .field("aperture", &CameraComponent::aperture)
        .range(0.7, 32.0)
        .step(0.1)
        .tooltip("Depth of field: f-number, smaller = blurrier background");
    registry.registerComponent<LightComponent>("Light")
        .field("kind", &LightComponent::kind)
        .enumNames({"Directional", "Point", "Spot"})
        .field("color", &LightComponent::color)
        .asColor()
        .field("intensity", &LightComponent::intensity)
        .range(0.0, 1000000.0)
        .field("range", &LightComponent::range)
        .range(0.0, 100000.0)
        .field("castsShadows", &LightComponent::castsShadows);
    registry.registerComponent<Decal>("Decal")
        .field("material", &Decal::material)
        .assetType("material")
        .tooltip("Empty = the built-in bullet hole")
        .field("size", &Decal::size)
        .step(0.05)
        .tooltip("Metres: x, y the picture, z how deep the box projects")
        .field("color", &Decal::color)
        .asColor()
        .field("fadeAngle", &Decal::fadeAngle)
        .range(0.05, 3.1)
        .step(0.05)
        .tooltip("Radians from the surface normal where it has faded out")
        .field("fadeDistance", &Decal::fadeDistance)
        .range(0.1, 100000.0)
        .tooltip("Metres from the camera where it has faded out")
        .field("normalStrength", &Decal::normalStrength)
        .range(0.0, 4.0)
        .step(0.05)
        .field("serial", &Decal::serial)
        .range(0, 1000000000)
        .tooltip("Spawn order: lower = older (the renderer keeps the newest)");
    registry.registerComponent<ReflectionProbe>("ReflectionProbe")
        .field("extents", &ReflectionProbe::extents)
        .range(0.1, 1000.0)
        .step(0.1)
        .tooltip("Half size of the influence box in metres (axis-aligned, centred on the entity)")
        .field("blendDistance", &ReflectionProbe::blendDistance)
        .range(0.0, 100.0)
        .step(0.1)
        .tooltip("Metres inside the box faces over which the probe fades out")
        .field("resolution", &ReflectionProbe::resolution)
        .range(32, 512)
        .tooltip("Side of the captured faces in pixels")
        .field("importance", &ReflectionProbe::importance)
        .range(-100, 100)
        .tooltip("Overlapping probes: the higher wins, equal ones are mixed");
    registry.registerComponent<FogVolume>("FogVolume")
        .field("size", &FogVolume::size)
        .range(0.1, 10000.0)
        .step(0.1)
        .tooltip("Full size of the box in metres (before the entity's scale)")
        .field("color", &FogVolume::color)
        .asColor()
        .field("density", &FogVolume::density)
        .range(0.0, 10.0)
        .step(0.01)
        .tooltip("Extinction in 1/m added inside the box")
        .field("blendDistance", &FogVolume::blendDistance)
        .range(0.0, 100.0)
        .step(0.1)
        .tooltip("Metres from the faces over which the fog fades out");
    registry.registerComponent<PostVolume>("PostVolume")
        .field("size", &PostVolume::size)
        .range(0.1, 10000.0)
        .step(0.1)
        .tooltip("Full size of the box in metres (before the entity's scale)")
        .field("blendDistance", &PostVolume::blendDistance)
        .range(0.0, 100.0)
        .step(0.1)
        .tooltip("Metres from the faces over which the grade fades in")
        .field("priority", &PostVolume::priority)
        .range(-100, 100)
        .tooltip("Overlapping volumes: applied in ascending order")
        .field("temperature", &PostVolume::temperature)
        .range(-1.0, 1.0)
        .step(0.01)
        .tooltip("White balance: -1 cooler, 1 warmer")
        .field("tint", &PostVolume::tint)
        .range(-1.0, 1.0)
        .step(0.01)
        .tooltip("-1 green, 1 magenta")
        .field("lift", &PostVolume::lift)
        .range(-0.5, 0.5)
        .step(0.01)
        .tooltip("Added to the shadows")
        .field("gamma", &PostVolume::gamma)
        .range(0.2, 3.0)
        .step(0.01)
        .tooltip("Midtones (above 1 brightens)")
        .field("gain", &PostVolume::gain)
        .range(0.0, 3.0)
        .step(0.01)
        .tooltip("Multiplies the highlights")
        .field("contrast", &PostVolume::contrast)
        .range(0.1, 3.0)
        .step(0.01)
        .tooltip("Around middle gray")
        .field("saturation", &PostVolume::saturation)
        .range(0.0, 3.0)
        .step(0.01)
        .tooltip("0 = black and white");
    registry.registerComponent<ReverbZone>("ReverbZone")
        .field("size", &ReverbZone::size)
        .range(0.1, 10000.0)
        .step(0.1)
        .tooltip("Full box size in metres (sphere: x is the diameter)")
        .field("sphere", &ReverbZone::sphere)
        .tooltip("A sphere instead of a box")
        .field("blendDistance", &ReverbZone::blendDistance)
        .range(0.0, 100.0)
        .step(0.1)
        .tooltip("Metres from the surface over which the reverb fades in")
        .field("roomSize", &ReverbZone::roomSize)
        .range(0.0, 1.0)
        .step(0.01)
        .tooltip("Length of the tail")
        .field("damping", &ReverbZone::damping)
        .range(0.0, 1.0)
        .step(0.01)
        .tooltip("High frequencies die faster")
        .field("wet", &ReverbZone::wet)
        .range(0.0, 1.0)
        .step(0.01)
        .tooltip("Level of the reverb in the mix")
        .field("send", &ReverbZone::send)
        .range(0.0, 1.0)
        .step(0.01)
        .tooltip("How much of each 3D sound enters the reverb");
    registry.registerComponent<ParticleEmitter>("ParticleEmitter")
        .field("effect", &ParticleEmitter::effect)
        .tooltip("Name of a project://particles/<name>.json (unknown = nothing)")
        .field("rateScale", &ParticleEmitter::rateScale)
        .range(0.0, 100.0)
        .step(0.05)
        .tooltip("Multiplies the effect's rate")
        .field("serial", &ParticleEmitter::serial)
        .range(0, 1000000000)
        .tooltip("Identity of a spawned effect (0 = the entity)");
    registry.registerComponent<RigidBody>("RigidBody")
        .field("kind", &RigidBody::kind)
        .enumNames({"Static", "Kinematic", "Dynamic"})
        .field("mass", &RigidBody::mass)
        .range(0.0, 1000000.0)
        .tooltip("kg, 0 = from the collider volume at 1000 kg/m^3")
        .field("friction", &RigidBody::friction)
        .range(0.0, 10.0)
        .step(0.05)
        .field("restitution", &RigidBody::restitution)
        .range(0.0, 1.0)
        .step(0.05)
        .field("linearDamping", &RigidBody::linearDamping)
        .range(0.0, 100.0)
        .field("angularDamping", &RigidBody::angularDamping)
        .range(0.0, 100.0)
        .field("gravityFactor", &RigidBody::gravityFactor)
        .range(-10.0, 10.0);
    registry.registerComponent<Collider>("Collider")
        .field("shape", &Collider::shape)
        .enumNames({"Box", "Sphere", "Capsule"})
        .field("halfExtents", &Collider::halfExtents)
        .step(0.1)
        .tooltip("Box: half the size along each axis, before the entity's scale")
        .field("radius", &Collider::radius)
        .range(0.001, 10000.0)
        .step(0.1)
        .tooltip("Sphere and capsule")
        .field("halfHeight", &Collider::halfHeight)
        .range(0.0, 10000.0)
        .step(0.1)
        .tooltip("Capsule: half the straight part")
        .field("layer", &Collider::layer)
        .tooltip("Physics layer name; empty = the default of the body kind")
        .field("surface", &Collider::surface)
        .tooltip("Surface name (footsteps, impacts); empty = default")
        .field("trigger", &Collider::trigger)
        .tooltip("Reports overlaps, blocks nothing")
        .field("contactEvents", &Collider::contactEvents)
        .field("enterEvent", &Collider::enterEvent)
        .tooltip("Game event when a body enters this trigger; the subject is the entering entity")
        .field("exitEvent", &Collider::exitEvent)
        .tooltip("Game event when a body leaves this trigger");
    registry.registerComponent<CharacterController>("CharacterController")
        .field("walkSpeed", &CharacterController::walkSpeed)
        .range(0.0, 100.0)
        .step(0.1)
        .field("runSpeed", &CharacterController::runSpeed)
        .range(0.0, 100.0)
        .step(0.1)
        .field("crouchSpeed", &CharacterController::crouchSpeed)
        .range(0.0, 100.0)
        .step(0.1)
        .field("jumpHeight", &CharacterController::jumpHeight)
        .range(0.0, 20.0)
        .step(0.1)
        .tooltip("Metres the feet rise on a jump; 0 = cannot jump")
        .field("radius", &CharacterController::radius)
        .range(0.05, 5.0)
        .step(0.05)
        .field("height", &CharacterController::height)
        .range(0.2, 10.0)
        .step(0.05)
        .tooltip("Standing, feet to top of head")
        .field("crouchHeight", &CharacterController::crouchHeight)
        .range(0.2, 10.0)
        .step(0.05)
        .field("stepHeight", &CharacterController::stepHeight)
        .range(0.0, 2.0)
        .step(0.05)
        .field("maxSlopeDegrees", &CharacterController::maxSlopeDegrees)
        .range(0.0, 89.0)
        .field("playerControlled", &CharacterController::playerControlled)
        .tooltip("Moved by the input actions Move, Jump, Crouch, Run")
        .field("customMovement", &CharacterController::customMovement)
        .tooltip("Game code sets the full velocity every tick (game::moveCharacter) and owns gravity and jumping")
        .field("groundAcceleration", &CharacterController::groundAcceleration)
        .range(0.0, 500.0)
        .step(0.5)
        .tooltip("m/s^2 towards the wanted speed on the ground; 0 = instant")
        .field("airAcceleration", &CharacterController::airAcceleration)
        .range(0.0, 500.0)
        .step(0.5)
        .tooltip("m/s^2 towards the wanted speed in the air; 0 = instant")
        .field("friction", &CharacterController::friction)
        .range(0.0, 500.0)
        .step(0.5)
        .tooltip("m/s^2 braking on the ground when no input; 0 = instant");
    registry.registerComponent<NavAgent>("NavAgent")
        .field("speed", &NavAgent::speed)
        .range(0.0, 100.0)
        .step(0.1)
        .tooltip("Metres per second along the path")
        .field("target", &NavAgent::target)
        .field("moveRequested", &NavAgent::moveRequested)
        .tooltip("Set by the game: start walking to target")
        .field("stopRequested", &NavAgent::stopRequested)
        .field("velocity", &NavAgent::velocity)
        .tooltip("Output: wanted horizontal velocity")
        .field("state", &NavAgent::state)
        .tooltip("Output: 0 Idle, 1 Moving, 2 Arrived, 3 Unreachable, 4 Stuck, 5 OffMesh")
        .field("pathStatus", &NavAgent::pathStatus)
        .tooltip("Output: 0 Found, 1 Partial, 2 StartOffMesh, 3 EndOffMesh, 4 Failed");
    registry.registerComponent<PlayerCamera>("PlayerCamera")
        .field("mode", &PlayerCamera::mode)
        .enumNames({"FirstPerson", "ThirdPerson"})
        .field("follow", &PlayerCamera::follow)
        .tooltip(
            "Name of the entity to follow; empty = the first playerControlled CharacterController")
        .field("armLength", &PlayerCamera::armLength)
        .range(0.1, 50.0)
        .step(0.1)
        .tooltip("Third person")
        .field("shoulderOffset", &PlayerCamera::shoulderOffset)
        .range(-5.0, 5.0)
        .step(0.1)
        .tooltip("Third person: metres to the right");
    registry.registerComponent<AnimatorComponent>("Animator")
        .field("controller", &AnimatorComponent::controller)
        .tooltip("project://anim/<name>.json; empty = loop `clip`")
        .field("clip", &AnimatorComponent::clip)
        .tooltip("Clip to loop without a controller; empty = the model's first clip")
        .field("speed", &AnimatorComponent::speed)
        .range(0.0, 10.0)
        .step(0.05);
    registry.registerComponent<IKTarget>("IKTarget")
        .field("root", &IKTarget::root)
        .tooltip("Joint name: the first joint of the chain")
        .field("mid", &IKTarget::mid)
        .tooltip("Middle joint (elbow, knee); empty = look-at over the joints from root down to end")
        .field("end", &IKTarget::end)
        .tooltip("Joint that reaches the target (wrist, ankle) or looks at it (head)")
        .field("position", &IKTarget::position)
        .tooltip("World position to reach or look at")
        .field("pole", &IKTarget::pole)
        .tooltip("World position the elbow/knee bends towards")
        .field("usePole", &IKTarget::usePole)
        .field("forward", &IKTarget::forward)
        .tooltip("Look-at: the joint's local axis that points at the target")
        .field("weight", &IKTarget::weight)
        .range(0.0, 1.0)
        .step(0.05);
    registry.registerComponent<FootIK>("FootIK")
        .field("pelvis", &FootIK::pelvis)
        .field("leftHip", &FootIK::leftHip)
        .field("leftKnee", &FootIK::leftKnee)
        .field("leftAnkle", &FootIK::leftAnkle)
        .field("rightHip", &FootIK::rightHip)
        .field("rightKnee", &FootIK::rightKnee)
        .field("rightAnkle", &FootIK::rightAnkle)
        .field("weight", &FootIK::weight)
        .range(0.0, 1.0)
        .step(0.05)
        .field("rayUp", &FootIK::rayUp)
        .tooltip("The ray starts this far above the entity's origin")
        .range(0.0, 2.0)
        .step(0.05)
        .field("maxDrop", &FootIK::maxDrop)
        .tooltip("How far the ground may be below the origin")
        .range(0.0, 1.0)
        .step(0.05)
        .field("maxRaise", &FootIK::maxRaise)
        .tooltip("How far the ground may be above the origin")
        .range(0.0, 1.0)
        .step(0.05)
        .field("smooth", &FootIK::smooth)
        .tooltip("1/s: how fast the offsets follow the ground")
        .range(1.0, 60.0)
        .step(1.0)
        .field("alignFeet", &FootIK::alignFeet);
    registry.registerComponent<PrefabInstance>("PrefabInstance")
        .field("source", &PrefabInstance::source)
        .tooltip("The .prefab this entity is an instance of (Task 13.5)")
        .readOnly();
    registry.registerComponent<Static>("Static");
    registry.registerComponent<Saved>("Saved");
}

} // namespace stok
