#pragma once

#include "stok/scene/reflection.hpp"

#include <cstddef>
#include <cstdint>
#include <functional>
#include <initializer_list>
#include <string>
#include <string_view>
#include <vector>

// Reflection for data (Task 8.4, decision 063): plain structs that are not components (tuning tables, spawn tables, trigger definitions),
// with scalar fields, nested structs and lists, read from and written to JSON. Same field types and attributes as components (bool, integers,
// float, vec3, vec4, quat, string, Guid, enums by name; no Entity: data files outlive entities), registered in the same TypeRegistry:
//
//   struct Wave { std::string enemy = "grunt"; int count = 1; float delay = 0.0f; };
//   struct Spawns { float interval = 2.0f; Wave first; std::vector<Wave> waves; std::vector<float> weights; };
//   stok::registerStruct<Wave>(types, "mygame.Wave")
//       .field("enemy", &Wave::enemy).field("count", &Wave::count).range(1, 100).field("delay", &Wave::delay);
//   stok::registerStruct<Spawns>(types, "mygame.Spawns")
//       .field("interval", &Spawns::interval).range(0.1, 60)
//       .nested("first", &Spawns::first, "mygame.Wave")
//       .structList("waves", &Spawns::waves, "mygame.Wave")
//       .list("weights", &Spawns::weights);
//   Spawns spawns;
//   stok::readData(types, "mygame.Spawns", text, "project://data/spawns.json", spawns, &error);
//
// A struct named by nested/structList must be registered first and be of that C++ type (checked), so there are no cycles. A file may leave
// fields out (they keep the value the object had); an unknown field, a wrong JSON type, a value outside a range and an unknown enum name
// are errors that name the file and the path of the field: "project://data/spawns.json: waves[2].count: the value is outside the range".
// A list in a file replaces the list. Reading is all or nothing (readData). Unregistering a struct (module hot reload) is
// TypeRegistry::removeStruct.

namespace stok {

enum class DataFieldKind : uint8_t { Value, Struct, ValueList, StructList };

struct DataField {
    std::string name;
    DataFieldKind kind = DataFieldKind::Value;
    FieldInfo value;         // Value and ValueList: type and attributes; get/set take the address of the scalar (the member, or a list element)
    std::string structType;  // Struct and StructList: the registered name of the nested struct
    std::function<void *(void *)> address;         // Value and Struct: the member of an object
    std::function<size_t(const void *)> size;      // lists
    std::function<void(void *, size_t)> resize;    // lists: default-constructed new elements
    std::function<void *(void *, size_t)> element; // lists: address of element i
};

struct STOK_API DataTypeInfo {
    std::string name;
    size_t typeHash = 0; // of the C++ type, so a nested struct or a read can be checked against it
    std::vector<DataField> fields;
    // Whole objects of the type without knowing it (the DataStore, Task 8.5). They are code of whoever registered the struct, so they go away
    // with it (removeStruct): objects must be destroyed before that.
    std::function<void *()> create;                // new T()
    std::function<void(void *)> destroy;           // delete
    std::function<void(void *, void *)> assign;    // *dst = std::move(*src)

    const DataField *findField(std::string_view fieldName) const;
};

template <class T>
class StructBuilder;

// Registers a data struct (default-constructible, copyable). A duplicate or empty name is refused: the builder is not valid, errors() has a message.
template <class T>
StructBuilder<T> registerStruct(TypeRegistry &registry, std::string_view name);

template <class T>
class StructBuilder {
  public:
    StructBuilder(TypeRegistry *registry, DataTypeInfo *info) : registry_(registry), info_(info) {}

    bool valid() const { return info_ != nullptr; }

    // A scalar member (the field types of components, except Entity).
    template <class M>
    StructBuilder &field(std::string_view name, M T::*member);
    // A member that is itself a registered struct.
    template <class M>
    StructBuilder &nested(std::string_view name, M T::*member, std::string_view structType);
    // std::vector of scalars (not bool).
    template <class M>
    StructBuilder &list(std::string_view name, std::vector<M> T::*member);
    // std::vector of a registered struct.
    template <class M>
    StructBuilder &structList(std::string_view name, std::vector<M> T::*member, std::string_view structType);

    // Attributes of the scalar field or list before them.
    StructBuilder &tooltip(std::string_view text) { return attribute("tooltip", [&](FieldInfo &f) { f.tooltip = text; }); }
    StructBuilder &range(double min, double max) {
        return attribute("range", [&](FieldInfo &f) { f.min = min, f.max = max; });
    }
    StructBuilder &enumNames(std::initializer_list<const char *> names) {
        return attribute("enumNames", [&](FieldInfo &f) { f.enumNames.assign(names.begin(), names.end()); });
    }

  private:
    template <class F>
    StructBuilder &attribute(const char *what, F apply);
    bool begin(std::string_view name);
    bool checkNested(std::string_view name, std::string_view structType, size_t hash);

    TypeRegistry *registry_;
    DataTypeInfo *info_;
    int current_ = -1; // the field attributes apply to (a scalar or scalar list); -1 otherwise
};

// JSON ------------------------------------------------------------------------------------------------------------------------------

// Reads `text` into `object` of the registered struct `typeName`. `source` (a path or virtual path) is only used in messages. On failure `object` may
// be partly written: readData<T> below is all or nothing. False and one message ("source: path: reason") for the first problem.
STOK_API bool dataFromJson(const TypeRegistry &registry, std::string_view typeName, std::string_view text, std::string_view source, void *object,
                           std::string *error);
// The object as indented JSON in registration order, ending with a newline. Empty and a message if the type is unknown.
STOK_API std::string dataToJson(const TypeRegistry &registry, std::string_view typeName, const void *object, std::string *error);

// Typed and all or nothing: `out` changes only if the whole file is good. Refuses a type that is not registered under `typeName` as T.
template <class T>
bool readData(const TypeRegistry &registry, std::string_view typeName, std::string_view text, std::string_view source, T &out, std::string *error) {
    const DataTypeInfo *info = registry.findStruct(typeName);
    if (info && info->typeHash != entt::type_hash<T>::value()) {
        if (error) {
            *error = std::string(source) + ": '" + std::string(typeName) + "' is registered for another C++ type";
        }
        return false;
    }
    T temp = out;
    if (!dataFromJson(registry, typeName, text, source, &temp, error)) {
        return false;
    }
    out = std::move(temp);
    return true;
}

template <class T>
std::string writeData(const TypeRegistry &registry, std::string_view typeName, const T &object, std::string *error) {
    const DataTypeInfo *info = registry.findStruct(typeName);
    if (info && info->typeHash != entt::type_hash<T>::value()) {
        if (error) {
            *error = "'" + std::string(typeName) + "' is registered for another C++ type";
        }
        return {};
    }
    return dataToJson(registry, typeName, &object, error);
}

// Counters over the whole run: data.reads, data.read_failures, data.writes.
STOK_API void publishDataReflectionStats(FrameStats &out);

// Implementation ----------------------------------------------------------------------------------------------------------------------

template <class T>
StructBuilder<T> registerStruct(TypeRegistry &registry, std::string_view name) {
    DataTypeInfo *info = registry.addStruct(name);
    if (info) {
        info->typeHash = entt::type_hash<T>::value();
        info->create = [] { return static_cast<void *>(new T()); };
        info->destroy = [](void *object) { delete static_cast<T *>(object); };
        info->assign = [](void *to, void *from) { *static_cast<T *>(to) = std::move(*static_cast<T *>(from)); };
    }
    return StructBuilder<T>(&registry, info);
}

template <class T>
bool StructBuilder<T>::begin(std::string_view name) {
    current_ = -1;
    if (!info_) {
        return false;
    }
    if (info_->findField(name)) {
        registry_->addError("struct '" + info_->name + "': field '" + std::string(name) + "' is registered twice");
        return false;
    }
    return true;
}

template <class T>
bool StructBuilder<T>::checkNested(std::string_view name, std::string_view structType, size_t hash) {
    const DataTypeInfo *nested = registry_->findStruct(structType);
    if (!nested) {
        registry_->addError("struct '" + info_->name + "', field '" + std::string(name) + "': struct '" + std::string(structType) +
                            "' is not registered (register it first)");
        return false;
    }
    if (nested->typeHash != hash) {
        registry_->addError("struct '" + info_->name + "', field '" + std::string(name) + "': '" + std::string(structType) +
                            "' is registered for another C++ type than the member's");
        return false;
    }
    return true;
}

template <class T>
template <class M>
StructBuilder<T> &StructBuilder<T>::field(std::string_view name, M T::*member) {
    if (!begin(name)) {
        return *this;
    }
    constexpr FieldType type = detail::fieldTypeOf<M>();
    if constexpr (type == FieldType::Count_ || type == FieldType::EntityRef) {
        registry_->addError("struct '" + info_->name + "', field '" + std::string(name) +
                            "': the type is not a supported data field type (bool, integer, float, vec3, vec4, quat, string, Guid, enum); use nested or list for structs");
    } else {
        DataField f;
        f.name = std::string(name);
        f.kind = DataFieldKind::Value;
        f.value.name = f.name;
        f.value.type = type;
        f.value.displayName = f.name;
        f.value.get = [](const void *scalar) { return detail::toValue(*static_cast<const M *>(scalar)); };
        f.value.set = [](void *scalar, const FieldValue &value, std::string *error) { return detail::fromValue(*static_cast<M *>(scalar), value, error); };
        f.address = [member](void *object) -> void * { return &(static_cast<T *>(object)->*member); };
        info_->fields.push_back(std::move(f));
        current_ = static_cast<int>(info_->fields.size()) - 1;
    }
    return *this;
}

template <class T>
template <class M>
StructBuilder<T> &StructBuilder<T>::nested(std::string_view name, M T::*member, std::string_view structType) {
    if (!begin(name) || !checkNested(name, structType, entt::type_hash<M>::value())) {
        return *this;
    }
    DataField f;
    f.name = std::string(name);
    f.kind = DataFieldKind::Struct;
    f.structType = std::string(structType);
    f.address = [member](void *object) -> void * { return &(static_cast<T *>(object)->*member); };
    info_->fields.push_back(std::move(f));
    return *this;
}

template <class T>
template <class M>
StructBuilder<T> &StructBuilder<T>::list(std::string_view name, std::vector<M> T::*member) {
    if (!begin(name)) {
        return *this;
    }
    constexpr FieldType type = detail::fieldTypeOf<M>();
    if constexpr (type == FieldType::Count_ || type == FieldType::EntityRef || std::is_same_v<M, bool>) {
        registry_->addError("struct '" + info_->name + "', list '" + std::string(name) +
                            "': the element type is not supported (integer, float, vec3, vec4, quat, string, Guid, enum; not bool); use structList for structs");
    } else {
        DataField f;
        f.name = std::string(name);
        f.kind = DataFieldKind::ValueList;
        f.value.name = f.name;
        f.value.type = type;
        f.value.displayName = f.name;
        f.value.get = [](const void *scalar) { return detail::toValue(*static_cast<const M *>(scalar)); };
        f.value.set = [](void *scalar, const FieldValue &value, std::string *error) { return detail::fromValue(*static_cast<M *>(scalar), value, error); };
        f.size = [member](const void *object) { return (static_cast<const T *>(object)->*member).size(); };
        f.resize = [member](void *object, size_t count) { (static_cast<T *>(object)->*member).resize(count); };
        f.element = [member](void *object, size_t index) -> void * { return &(static_cast<T *>(object)->*member)[index]; };
        info_->fields.push_back(std::move(f));
        current_ = static_cast<int>(info_->fields.size()) - 1;
    }
    return *this;
}

template <class T>
template <class M>
StructBuilder<T> &StructBuilder<T>::structList(std::string_view name, std::vector<M> T::*member, std::string_view structType) {
    if (!begin(name) || !checkNested(name, structType, entt::type_hash<M>::value())) {
        return *this;
    }
    DataField f;
    f.name = std::string(name);
    f.kind = DataFieldKind::StructList;
    f.structType = std::string(structType);
    f.size = [member](const void *object) { return (static_cast<const T *>(object)->*member).size(); };
    f.resize = [member](void *object, size_t count) { (static_cast<T *>(object)->*member).resize(count); };
    f.element = [member](void *object, size_t index) -> void * { return &(static_cast<T *>(object)->*member)[index]; };
    info_->fields.push_back(std::move(f));
    return *this;
}

template <class T>
template <class F>
StructBuilder<T> &StructBuilder<T>::attribute(const char *what, F apply) {
    if (!info_) {
        return *this;
    }
    if (current_ < 0) {
        registry_->addError("struct '" + info_->name + "': attribute '" + what + "' has no scalar field or scalar list before it");
        return *this;
    }
    apply(info_->fields[static_cast<size_t>(current_)].value);
    return *this;
}

} // namespace stok
