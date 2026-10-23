#include "stok/scene/data_reflection.hpp"

#include "scene/scene_log.hpp"
#include "stok/core/frame_stats.hpp"
#include "stok/core/profile.hpp"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <atomic>
#include <charconv>
#include <cstdlib>

namespace stok {

namespace {

using Json = nlohmann::ordered_json; // keys stay in registration order

std::atomic<int64_t> g_reads{0};
std::atomic<int64_t> g_readFailures{0};
std::atomic<int64_t> g_writes{0};

// A float in its shortest form that reads back as the same float, as a double that prints short (as scene files do).
double shortest(float value) {
    char buffer[64];
    const auto result = std::to_chars(buffer, buffer + sizeof(buffer), value);
    return std::strtod(std::string(buffer, result.ptr).c_str(), nullptr);
}

Json valueToJson(const FieldInfo &field, const FieldValue &value) {
    switch (field.type) {
    case FieldType::Bool: return std::get<bool>(value);
    case FieldType::Int: return std::get<int64_t>(value);
    case FieldType::Float: return shortest(std::get<float>(value));
    case FieldType::Vec3: {
        const glm::vec3 v = std::get<glm::vec3>(value);
        return Json::array({shortest(v.x), shortest(v.y), shortest(v.z)});
    }
    case FieldType::Quat: {
        const glm::quat q = std::get<glm::quat>(value);
        return Json::array({shortest(q.x), shortest(q.y), shortest(q.z), shortest(q.w)});
    }
    case FieldType::Color: {
        const glm::vec4 v = std::get<glm::vec4>(value);
        return Json::array({shortest(v.x), shortest(v.y), shortest(v.z), shortest(v.w)});
    }
    case FieldType::String: return std::get<std::string>(value);
    case FieldType::Guid: {
        const Guid guid = std::get<Guid>(value);
        return guid.isNull() ? Json(nullptr) : Json(guid.toString());
    }
    case FieldType::Enum: {
        const int64_t index = std::get<int64_t>(value);
        if (index >= 0 && index < static_cast<int64_t>(field.enumNames.size())) {
            return field.enumNames[static_cast<size_t>(index)];
        }
        return index;
    }
    case FieldType::EntityRef:
    case FieldType::Count_: break;
    }
    return nullptr;
}

bool numberArray(const Json &json, size_t count, float *out) {
    if (!json.is_array() || json.size() != count) {
        return false;
    }
    for (size_t i = 0; i < count; ++i) {
        if (!json[i].is_number()) {
            return false;
        }
        out[i] = json[i].get<float>();
    }
    return true;
}

std::optional<FieldValue> jsonToValue(const FieldInfo &field, const Json &json, std::string *error) {
    auto fail = [&](const char *text) -> std::optional<FieldValue> {
        *error = std::string("expects ") + text;
        return std::nullopt;
    };
    switch (field.type) {
    case FieldType::Bool:
        if (!json.is_boolean()) return fail("true or false");
        return json.get<bool>();
    case FieldType::Int:
        if (!json.is_number_integer()) return fail("an integer");
        return json.get<int64_t>();
    case FieldType::Float:
        if (!json.is_number()) return fail("a number");
        return json.get<float>();
    case FieldType::Vec3: {
        float v[3];
        if (!numberArray(json, 3, v)) return fail("an array of 3 numbers");
        return glm::vec3(v[0], v[1], v[2]);
    }
    case FieldType::Quat: {
        float v[4];
        if (!numberArray(json, 4, v)) return fail("an array of 4 numbers (x, y, z, w)");
        return glm::quat(v[3], v[0], v[1], v[2]);
    }
    case FieldType::Color: {
        float v[4];
        if (!numberArray(json, 4, v)) return fail("an array of 4 numbers (r, g, b, a)");
        return glm::vec4(v[0], v[1], v[2], v[3]);
    }
    case FieldType::String:
        if (!json.is_string()) return fail("a string");
        return json.get<std::string>();
    case FieldType::Guid: {
        if (json.is_null()) return Guid{};
        const std::optional<Guid> guid = json.is_string() ? Guid::parse(json.get<std::string>()) : std::nullopt;
        if (!guid) return fail("null or 32 hex digits");
        return *guid;
    }
    case FieldType::Enum: {
        if (json.is_string()) {
            const std::string name = json.get<std::string>();
            const auto it = std::find(field.enumNames.begin(), field.enumNames.end(), name);
            if (it == field.enumNames.end()) {
                std::string names;
                for (const std::string &n : field.enumNames) {
                    names += (names.empty() ? "" : ", ") + n;
                }
                *error = "'" + name + "' is not one of: " + names;
                return std::nullopt;
            }
            return static_cast<int64_t>(it - field.enumNames.begin());
        }
        if (json.is_number_integer() && field.enumNames.empty()) return json.get<int64_t>();
        return fail("a name");
    }
    case FieldType::EntityRef:
    case FieldType::Count_: break;
    }
    *error = "has an unsupported type";
    return std::nullopt;
}

std::string joinPath(const std::string &path, const std::string &name) {
    return path.empty() ? name : path + "." + name;
}

class Reader {
  public:
    Reader(const TypeRegistry &registry, std::string source, std::string *error) : registry_(registry), source_(std::move(source)), error_(error) {}

    bool readStruct(const DataTypeInfo &type, const Json &json, void *object, const std::string &path) {
        if (!json.is_object()) {
            return fail(path, "expects an object");
        }
        for (const auto &[key, value] : json.items()) {
            if (path.empty() && key == "$type") { // names the struct in a data file (DataStore, Task 8.5); not a field
                continue;
            }
            const DataField *field = type.findField(key);
            if (!field) {
                std::string known;
                for (const DataField &f : type.fields) {
                    known += (known.empty() ? "" : ", ") + f.name;
                }
                return fail(joinPath(path, key), "unknown field of '" + type.name + "' (known: " + known + ")");
            }
            if (!readField(*field, value, object, joinPath(path, key))) {
                return false;
            }
        }
        return true;
    }

  private:
    bool fail(const std::string &path, const std::string &text) {
        if (error_) {
            *error_ = source_ + ": " + (path.empty() ? "" : path + ": ") + text;
        }
        return false;
    }

    bool readScalar(const FieldInfo &field, const Json &json, void *scalar, const std::string &path) {
        std::string reason;
        const std::optional<FieldValue> value = jsonToValue(field, json, &reason);
        if (!value) {
            return fail(path, reason);
        }
        if (!TypeRegistry::validate(field, *value, &reason) || !field.set(scalar, *value, &reason)) {
            return fail(path, reason);
        }
        return true;
    }

    const DataTypeInfo *nestedType(const DataField &field, const std::string &path) {
        const DataTypeInfo *type = registry_.findStruct(field.structType);
        if (!type) {
            fail(path, "the struct '" + field.structType + "' is not registered (is its module loaded?)");
        }
        return type;
    }

    bool readField(const DataField &field, const Json &json, void *object, const std::string &path) {
        switch (field.kind) {
        case DataFieldKind::Value: return readScalar(field.value, json, field.address(object), path);
        case DataFieldKind::Struct: {
            const DataTypeInfo *type = nestedType(field, path);
            return type && readStruct(*type, json, field.address(object), path);
        }
        case DataFieldKind::ValueList: {
            if (!json.is_array()) {
                return fail(path, "expects an array");
            }
            field.resize(object, 0); // a list in a file replaces the list
            field.resize(object, json.size());
            for (size_t i = 0; i < json.size(); ++i) {
                if (!readScalar(field.value, json[i], field.element(object, i), path + "[" + std::to_string(i) + "]")) {
                    return false;
                }
            }
            return true;
        }
        case DataFieldKind::StructList: {
            if (!json.is_array()) {
                return fail(path, "expects an array");
            }
            const DataTypeInfo *type = nestedType(field, path);
            if (!type) {
                return false;
            }
            field.resize(object, 0);
            field.resize(object, json.size());
            for (size_t i = 0; i < json.size(); ++i) {
                if (!readStruct(*type, json[i], field.element(object, i), path + "[" + std::to_string(i) + "]")) {
                    return false;
                }
            }
            return true;
        }
        }
        return fail(path, "has an unsupported kind");
    }

    const TypeRegistry &registry_;
    std::string source_;
    std::string *error_;
};

Json structToJson(const TypeRegistry &registry, const DataTypeInfo &type, void *object) {
    Json out = Json::object();
    for (const DataField &field : type.fields) {
        switch (field.kind) {
        case DataFieldKind::Value: out[field.name] = valueToJson(field.value, field.value.get(field.address(object))); break;
        case DataFieldKind::Struct: {
            const DataTypeInfo *nested = registry.findStruct(field.structType);
            out[field.name] = nested ? structToJson(registry, *nested, field.address(object)) : Json(nullptr);
            break;
        }
        case DataFieldKind::ValueList: {
            Json list = Json::array();
            for (size_t i = 0, n = field.size(object); i < n; ++i) {
                list.push_back(valueToJson(field.value, field.value.get(field.element(object, i))));
            }
            out[field.name] = std::move(list);
            break;
        }
        case DataFieldKind::StructList: {
            Json list = Json::array();
            const DataTypeInfo *nested = registry.findStruct(field.structType);
            for (size_t i = 0, n = field.size(object); i < n; ++i) {
                list.push_back(nested ? structToJson(registry, *nested, field.element(object, i)) : Json(nullptr));
            }
            out[field.name] = std::move(list);
            break;
        }
        }
    }
    return out;
}

} // namespace

const DataField *DataTypeInfo::findField(std::string_view fieldName) const {
    for (const DataField &f : fields) {
        if (f.name == fieldName) {
            return &f;
        }
    }
    return nullptr;
}

bool dataFromJson(const TypeRegistry &registry, std::string_view typeName, std::string_view text, std::string_view source, void *object,
                  std::string *error) {
    STOK_PROFILE_ZONE("dataFromJson");
    ++g_reads;
    std::string message;
    auto fail = [&](const std::string &reason) {
        ++g_readFailures;
        STOK_LOG_WARN(Scene, "data file refused: {}", reason);
        if (error) {
            *error = reason;
        }
        return false;
    };
    const DataTypeInfo *type = registry.findStruct(typeName);
    if (!type) {
        return fail(std::string(source) + ": the data struct '" + std::string(typeName) + "' is not registered");
    }
    Json json;
    try {
        json = Json::parse(text.begin(), text.end());
    } catch (const Json::exception &e) {
        return fail(std::string(source) + ": " + e.what());
    }
    Reader reader(registry, std::string(source), &message);
    if (!reader.readStruct(*type, json, object, "")) {
        return fail(message);
    }
    return true;
}

std::string dataToJson(const TypeRegistry &registry, std::string_view typeName, const void *object, std::string *error) {
    STOK_PROFILE_ZONE("dataToJson");
    const DataTypeInfo *type = registry.findStruct(typeName);
    if (!type) {
        if (error) {
            *error = "the data struct '" + std::string(typeName) + "' is not registered";
        }
        return {};
    }
    ++g_writes;
    // the accessors take a non-const object, they only read here
    return structToJson(registry, *type, const_cast<void *>(object)).dump(2) + "\n";
}

void publishDataReflectionStats(FrameStats &out) {
    out.setCounter("data.reads", g_reads.load());
    out.setCounter("data.read_failures", g_readFailures.load());
    out.setCounter("data.writes", g_writes.load());
}

} // namespace stok
