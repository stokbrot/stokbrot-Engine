#pragma once

#include "stok/core/export.hpp"
#include "stok/core/guid.hpp"
#include "stok/scene/world.hpp"

#include <glm/glm.hpp>
#include <glm/gtc/quaternion.hpp>

#include <cstdint>
#include <functional>
#include <initializer_list>
#include <limits>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <type_traits>
#include <variant>
#include <vector>

// Component reflection (Task 4.4, decision 027): names, fields, field types and attributes of components, so scene files, the editor's
// inspector and scripts can read and write them without knowing the C++ types. Components stay plain structs; a registration lists the
// fields once:
//
//   struct Health { float current = 100; float max = 100; };
//   stok::TypeRegistry registry;
//   registry.registerComponent<Health>("mygame.Health")
//       .field("current", &Health::current).range(0, 1000).tooltip("Hit points now")
//       .field("max", &Health::max).range(1, 1000);
//   registry.setField(world.registry(), entity, "mygame.Health", "current", 50.0f, &error);
//
// The field types are a closed set (so every file can be validated): bool, integers (stored as int64), float, glm::vec3, glm::quat,
// glm::vec4 (a colour), std::string, Guid, Entity (a reference to another entity, saved as its GUID) and enums (saved by name:
// give the names with enumNames right after the field). Anything else is refused at registration with a message (errors()).
// A field's attributes (displayName, tooltip, range, step, hidden, readOnly, assetType, asColor) follow the field they describe.
// Component names are unique and are what scene files contain: use "game.Name" for your own. The registry is not thread-safe.

namespace stok {

class FrameStats;
struct DataTypeInfo; // stok/scene/data_reflection.hpp

enum class FieldType : uint8_t { Bool, Int, Float, Vec3, Quat, Color, String, Guid, EntityRef, Enum, Count_ };
STOK_API const char *fieldTypeName(FieldType type); // "bool", "int", "float", "vec3", "quat", "color", "string", "guid", "entity", "enum"

// A field's value; an enum is its index in enumNames (as int64), a colour is a vec4 (rgba, linear).
using FieldValue = std::variant<bool, int64_t, float, glm::vec3, glm::quat, glm::vec4, std::string, Guid, Entity>;

struct FieldInfo {
    std::string name;
    FieldType type = FieldType::Bool;
    std::string displayName; // defaults to the name
    std::string tooltip;
    std::string assetType;   // for a Guid field: "model", "texture", "material" (the editor's picker)
    std::optional<double> min, max; // numeric fields: a set outside the range is refused
    double step = 0.0;
    bool hidden = false;   // not shown in the inspector (still saved)
    bool readOnly = false; // shown, not editable (still saved)
    bool isColor = false;  // a vec3 edited as a colour
    std::vector<std::string> enumNames;

    std::function<FieldValue(const void *component)> get;
    std::function<bool(void *component, const FieldValue &value, std::string *error)> set;
};

struct STOK_API ComponentInfo {
    std::string name;
    std::vector<FieldInfo> fields;
    bool isTag = false; // no data (Static)

    const FieldInfo *findField(std::string_view fieldName) const;

    std::function<bool(const entt::registry &, Entity)> has;
    std::function<void(entt::registry &, Entity)> add;    // default-constructed; replaces an existing one
    std::function<void(entt::registry &, Entity)> remove;
    std::function<void *(entt::registry &, Entity)> get;  // null if the entity has none (a tag gives a non-null dummy when present)
    std::function<const void *(const entt::registry &, Entity)> getConst;
    std::function<void(entt::registry &)> dropStorage; // discards the component's pool (every instance); module hot reload, Task 8.3
};

class TypeRegistry;

namespace detail {

template <class M>
constexpr FieldType fieldTypeOf() {
    if constexpr (std::is_same_v<M, bool>) {
        return FieldType::Bool;
    } else if constexpr (std::is_same_v<M, float>) {
        return FieldType::Float;
    } else if constexpr (std::is_same_v<M, glm::vec3>) {
        return FieldType::Vec3;
    } else if constexpr (std::is_same_v<M, glm::vec4>) {
        return FieldType::Color;
    } else if constexpr (std::is_same_v<M, glm::quat>) {
        return FieldType::Quat;
    } else if constexpr (std::is_same_v<M, std::string>) {
        return FieldType::String;
    } else if constexpr (std::is_same_v<M, Guid>) {
        return FieldType::Guid;
    } else if constexpr (std::is_same_v<M, Entity>) {
        return FieldType::EntityRef;
    } else if constexpr (std::is_enum_v<M>) {
        return FieldType::Enum;
    } else if constexpr (std::is_integral_v<M>) {
        return FieldType::Int;
    } else {
        return FieldType::Count_; // unsupported
    }
}

template <class M>
FieldValue toValue(const M &member) {
    if constexpr (std::is_enum_v<M> && !std::is_same_v<M, Entity>) {
        return static_cast<int64_t>(member);
    } else if constexpr (std::is_integral_v<M> && !std::is_same_v<M, bool>) {
        return static_cast<int64_t>(member);
    } else {
        return member;
    }
}

// Stores `value` into `member`; false and a message if the value has the wrong type or does not fit.
template <class M>
bool fromValue(M &member, const FieldValue &value, std::string *error) {
    if constexpr ((std::is_enum_v<M> && !std::is_same_v<M, Entity>) || (std::is_integral_v<M> && !std::is_same_v<M, bool>)) {
        const int64_t *v = std::get_if<int64_t>(&value);
        if (!v) {
            if (error) {
                *error = "expects an integer";
            }
            return false;
        }
        if constexpr (std::is_integral_v<M>) {
            if (*v < static_cast<int64_t>(std::numeric_limits<M>::min()) ||
                (*v > 0 && static_cast<uint64_t>(*v) > static_cast<uint64_t>(std::numeric_limits<M>::max()))) {
                if (error) {
                    *error = "the value does not fit the field's integer type";
                }
                return false;
            }
        }
        member = static_cast<M>(*v);
        return true;
    } else {
        const M *v = std::get_if<M>(&value);
        if (!v) {
            if (error) {
                *error = std::string("expects a ") + fieldTypeName(fieldTypeOf<M>());
            }
            return false;
        }
        member = *v;
        return true;
    }
}

} // namespace detail

// Returned by registerComponent; each call describes the component (field) before it. Not valid after the registry is destroyed.
template <class T>
class ComponentBuilder {
  public:
    ComponentBuilder(TypeRegistry *registry, ComponentInfo *info) : registry_(registry), info_(info) {}

    bool valid() const { return info_ != nullptr; } // false if the component name was refused (later calls do nothing)

    template <class M>
    ComponentBuilder &field(std::string_view name, M T::*member);

    // Selects an already registered field, so the attributes that follow apply to it (game::Describe, decision 117). An unknown name is an error.
    ComponentBuilder &on(std::string_view fieldName);

    ComponentBuilder &displayName(std::string_view text) { return attribute("displayName", [&](FieldInfo &f) { f.displayName = text; }); }
    ComponentBuilder &tooltip(std::string_view text) { return attribute("tooltip", [&](FieldInfo &f) { f.tooltip = text; }); }
    ComponentBuilder &assetType(std::string_view type) { return attribute("assetType", [&](FieldInfo &f) { f.assetType = type; }); }
    ComponentBuilder &range(double min, double max) {
        return attribute("range", [&](FieldInfo &f) { f.min = min, f.max = max; });
    }
    ComponentBuilder &step(double step) { return attribute("step", [&](FieldInfo &f) { f.step = step; }); }
    ComponentBuilder &hidden() { return attribute("hidden", [](FieldInfo &f) { f.hidden = true; }); }
    ComponentBuilder &readOnly() { return attribute("readOnly", [](FieldInfo &f) { f.readOnly = true; }); }
    ComponentBuilder &asColor() { return attribute("asColor", [](FieldInfo &f) { f.isColor = true; }); }
    ComponentBuilder &enumNames(std::initializer_list<const char *> names) {
        return attribute("enumNames", [&](FieldInfo &f) {
            f.enumNames.assign(names.begin(), names.end());
        });
    }

  private:
    template <class F>
    ComponentBuilder &attribute(const char *what, F apply);

    TypeRegistry *registry_;
    ComponentInfo *info_;
    int current_ = -1; // index of the field the attributes apply to; -1 after a refused field
};

class STOK_API TypeRegistry {
  public:
    TypeRegistry();
    ~TypeRegistry();
    TypeRegistry(const TypeRegistry &) = delete;
    TypeRegistry &operator=(const TypeRegistry &) = delete;

    // Registers a component. A duplicate name (or an empty one) is refused: the builder is not valid, a message is added to errors().
    template <class T>
    ComponentBuilder<T> registerComponent(std::string_view name);

    const ComponentInfo *find(std::string_view name) const;
    std::vector<const ComponentInfo *> components() const; // in registration order
    // Forgets a component (module hot reload, Task 8.3): the name can be registered again. False if unknown. Pointers to its ComponentInfo
    // become invalid. The caller has dropped the component's pool from every registry first (ComponentInfo::dropStorage).
    bool removeComponent(std::string_view name);

    // Data structs (Task 8.4, stok/scene/data_reflection.hpp). Names share no namespace with components.
    const DataTypeInfo *findStruct(std::string_view name) const;
    std::vector<const DataTypeInfo *> structs() const; // in registration order
    // Forgets a data struct (module hot reload): the name can be registered again. False if unknown. Pointers to it become invalid; structs that
    // name it as a nested type fail to read until it is registered again.
    bool removeStruct(std::string_view name);

    // Value of a field of a live entity's component. nullopt and a message if the entity is dead, lacks the component, or a name is unknown.
    std::optional<FieldValue> getField(const entt::registry &registry, Entity entity, std::string_view component, std::string_view field,
                                       std::string *error) const;
    // Changes a field. Refuses (false, message, nothing changed): unknown names, a read-only field, a value of the wrong type, outside the
    // range, or an enum index outside enumNames.
    bool setField(entt::registry &registry, Entity entity, std::string_view component, std::string_view field, const FieldValue &value,
                  std::string *error) const;

    // The checks of setField without the entity: range and enum index. False and a message if the value is not acceptable for the field
    // (a wrong value type is found by FieldInfo::set). Does not look at readOnly: scene loading writes read-only fields too.
    static bool validate(const FieldInfo &field, const FieldValue &value, std::string *error);

    // Everything refused at registration so far (duplicate names, unsupported field types, attributes without a field), one text each.
    const std::vector<std::string> &errors() const { return errors_; }

    void publishStats(FrameStats &out) const; // scene.reflection.components, .fields, .refused

    // For ComponentBuilder: adds an empty component entry; null (and an error text) for a duplicate or empty name.
    ComponentInfo *addComponent(std::string_view name);
    DataTypeInfo *addStruct(std::string_view name); // for registerStruct
    void addError(std::string text);

  private:
    std::vector<std::unique_ptr<ComponentInfo>> components_;
    std::vector<std::unique_ptr<DataTypeInfo>> structs_;
    std::vector<std::string> errors_;
};

// The components of the scene module (Name, IdComponent, Transform, MeshRenderer, CameraComponent, LightComponent, Static, Saved).
STOK_API void registerBuiltinComponents(TypeRegistry &registry);

template <class T>
ComponentBuilder<T> TypeRegistry::registerComponent(std::string_view name) {
    ComponentInfo *info = addComponent(name);
    if (info) {
        info->isTag = std::is_empty_v<T>;
        info->has = [](const entt::registry &r, Entity e) { return r.all_of<T>(e); };
        info->add = [](entt::registry &r, Entity e) { r.emplace_or_replace<T>(e); };
        info->remove = [](entt::registry &r, Entity e) { r.remove<T>(e); };
        info->dropStorage = [](entt::registry &r) { r.reset(entt::type_hash<T>::value()); };
        if constexpr (std::is_empty_v<T>) {
            static const char dummy = 0; // a tag has no storage to point to
            info->get = [](entt::registry &r, Entity e) -> void * { return r.all_of<T>(e) ? const_cast<char *>(&dummy) : nullptr; };
            info->getConst = [](const entt::registry &r, Entity e) -> const void * { return r.all_of<T>(e) ? &dummy : nullptr; };
        } else {
            info->get = [](entt::registry &r, Entity e) -> void * { return r.try_get<T>(e); };
            info->getConst = [](const entt::registry &r, Entity e) -> const void * { return r.try_get<T>(e); };
        }
    }
    return ComponentBuilder<T>(this, info);
}

template <class T>
template <class M>
ComponentBuilder<T> &ComponentBuilder<T>::field(std::string_view name, M T::*member) {
    if (!info_) {
        return *this;
    }
    constexpr FieldType type = detail::fieldTypeOf<M>();
    current_ = -1;
    if constexpr (type == FieldType::Count_) {
        registry_->addError("component '" + info_->name + "', field '" + std::string(name) +
                            "': the type is not one of the supported field types (bool, integer, float, vec3, vec4, quat, string, Guid, Entity, enum)");
        return *this;
    } else {
        if (info_->findField(name)) {
            registry_->addError("component '" + info_->name + "': field '" + std::string(name) + "' is registered twice");
            return *this;
        }
        FieldInfo f;
        f.name = std::string(name);
        f.displayName = f.name;
        f.type = type;
        f.get = [member](const void *component) { return detail::toValue(static_cast<const T *>(component)->*member); };
        f.set = [member](void *component, const FieldValue &value, std::string *error) {
            return detail::fromValue(static_cast<T *>(component)->*member, value, error);
        };
        info_->fields.push_back(std::move(f));
        current_ = static_cast<int>(info_->fields.size()) - 1;
        return *this;
    }
}

template <class T>
ComponentBuilder<T> &ComponentBuilder<T>::on(std::string_view fieldName) {
    if (!info_) {
        return *this;
    }
    current_ = -1;
    for (size_t i = 0; i < info_->fields.size(); ++i) {
        if (info_->fields[i].name == fieldName) {
            current_ = static_cast<int>(i);
            return *this;
        }
    }
    registry_->addError("component '" + info_->name + "': on(\"" + std::string(fieldName) + "\") names no registered field");
    return *this;
}

template <class T>
template <class F>
ComponentBuilder<T> &ComponentBuilder<T>::attribute(const char *what, F apply) {
    if (!info_) {
        return *this;
    }
    if (current_ < 0) {
        registry_->addError("component '" + info_->name + "': attribute '" + what + "' has no field before it");
        return *this;
    }
    apply(info_->fields[static_cast<size_t>(current_)]);
    return *this;
}

} // namespace stok
