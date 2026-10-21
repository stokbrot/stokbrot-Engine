#include "stok/scene/serialization.hpp"

#include "scene/scene_log.hpp"
#include "stok/core/frame_stats.hpp"
#include "stok/core/profile.hpp"
#include "stok/scene/components.hpp"
#include "stok/scene/transform.hpp"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <charconv>
#include <cstdlib>
#include <fstream>
#include <functional>
#include <sstream>
#include <unordered_map>
#include <unordered_set>

namespace stok {

namespace {

using Json = nlohmann::json;

constexpr const char *ID_COMPONENT_NAME = "Id"; // written as the entity's "id", never as a component

SceneStats g_stats;

// A float in its shortest form that reads back as the same float, as a double that prints short.
double shortest(float value) {
    char buffer[64];
    const auto result = std::to_chars(buffer, buffer + sizeof(buffer), value);
    return std::strtod(std::string(buffer, result.ptr).c_str(), nullptr);
}

Json guidToJson(Guid guid) {
    return guid.isNull() ? Json(nullptr) : Json(guid.toString());
}

// `saved` tells whether an entity ends up in the file: a reference to one that does not (left out by a filter, outside a prefab) is written as null
Json valueToJson(const FieldInfo &field, const FieldValue &value, const World &world, const std::function<bool(Entity)> &saved) {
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
    case FieldType::Guid: return guidToJson(std::get<Guid>(value));
    case FieldType::EntityRef: {
        const Entity target = std::get<Entity>(value);
        const IdComponent *id = world.valid(target) && saved(target) ? world.registry().try_get<IdComponent>(target) : nullptr;
        return id ? guidToJson(id->guid) : Json(nullptr);
    }
    case FieldType::Enum: {
        const int64_t index = std::get<int64_t>(value);
        if (!field.enumNames.empty() && index >= 0 && index < static_cast<int64_t>(field.enumNames.size())) {
            return field.enumNames[static_cast<size_t>(index)];
        }
        return index;
    }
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

// The value of a field from its JSON; nullopt and a message otherwise. `entities` maps a GUID in the file to the created entity.
std::optional<FieldValue> jsonToValue(const FieldInfo &field, const Json &json, const std::unordered_map<Guid, Entity> &entities,
                                      std::string *error) {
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
    case FieldType::EntityRef: {
        if (json.is_null()) return Entity{entt::null};
        const std::optional<Guid> guid = json.is_string() ? Guid::parse(json.get<std::string>()) : std::nullopt;
        if (!guid) return fail("null or the 32 hex digits of an entity id");
        const auto found = entities.find(*guid);
        if (found == entities.end()) {
            *error = "refers to entity " + guid->toString() + ", which is not in the file";
            return std::nullopt;
        }
        return found->second;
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
    case FieldType::Count_: break;
    }
    *error = "has an unsupported type";
    return std::nullopt;
}

} // namespace

void ensureEntityIds(World &world) {
    entt::registry &reg = world.registry();
    std::vector<Entity> missing;
    for (const Entity e : reg.view<entt::entity>()) {
        if (!reg.all_of<IdComponent>(e)) {
            missing.push_back(e);
        }
    }
    for (const Entity e : missing) {
        reg.emplace<IdComponent>(e, IdComponent{Guid::generate()});
    }
}

namespace {

// `subtreeRoot` != null: only that entity and its descendants are saved, the root without a parent (a prefab)
std::string saveScene(World &world, const TypeRegistry &registry, const std::function<bool(const World &, Entity)> &include, Entity subtreeRoot) {
    STOK_PROFILE_ZONE("saveScene");
    ensureEntityIds(world);
    const entt::registry &reg = world.registry();

    // an entity is saved if `include` allows it and its parent is saved
    std::unordered_map<Entity, bool> included;
    std::function<bool(Entity)> isIncluded = [&](Entity e) {
        const auto cached = included.find(e);
        if (cached != included.end()) {
            return cached->second;
        }
        const Entity parent = parentOf(world, e);
        bool result = !include || include(world, e);
        if (subtreeRoot == entt::null) {
            result = result && (parent == entt::null || isIncluded(parent));
        } else if (e != subtreeRoot) {
            result = result && parent != entt::null && isIncluded(parent);
        }
        included[e] = result;
        return result;
    };

    std::vector<std::pair<Guid, Entity>> order;
    for (auto [e, id] : reg.view<IdComponent>().each()) {
        if (isIncluded(e)) {
            order.emplace_back(id.guid, e);
        }
    }
    std::sort(order.begin(), order.end());

    Json entities = Json::array();
    for (const auto &[guid, e] : order) {
        Json entity = Json::object();
        entity["id"] = guid.toString();
        const Entity parent = e == subtreeRoot ? Entity{entt::null} : parentOf(world, e);
        if (parent != entt::null) {
            entity["parent"] = reg.get<IdComponent>(parent).guid.toString();
            int64_t index = 0;
            for (const Entity sibling : childrenOf(world, parent)) {
                if (sibling == e) {
                    break;
                }
                index += isIncluded(sibling) ? 1 : 0;
            }
            entity["index"] = index;
        }
        Json components = Json::object();
        for (const ComponentInfo *info : registry.components()) {
            if (info->name == ID_COMPONENT_NAME || !info->has(reg, e)) {
                continue;
            }
            Json fields = Json::object();
            if (!info->isTag) {
                const void *data = info->getConst(reg, e);
                for (const FieldInfo &field : info->fields) {
                    fields[field.name] = valueToJson(field, field.get(data), world, isIncluded);
                }
            }
            components[info->name] = std::move(fields);
        }
        if (const UnknownComponents *unknown = reg.try_get<UnknownComponents>(e)) {
            for (const auto &[name, text] : unknown->byName) {
                components[name] = Json::parse(text);
            }
        }
        entity["components"] = std::move(components);
        entities.push_back(std::move(entity));
    }

    Json root = Json::object();
    root["format"] = SCENE_FORMAT;
    root["version"] = SCENE_VERSION;
    root["entities"] = std::move(entities);
    ++g_stats.saves;
    g_stats.entitiesSaved += static_cast<int64_t>(order.size());
    return root.dump(2) + "\n";
}

bool writeFileAtomic(const std::filesystem::path &path, const std::string &text, std::string *error) {
    namespace fs = std::filesystem;
    std::error_code ec;
    if (path.has_parent_path()) {
        fs::create_directories(path.parent_path(), ec);
    }
    const fs::path temp = path.string() + ".tmp";
    {
        std::ofstream out(temp, std::ios::binary | std::ios::trunc);
        out.write(text.data(), static_cast<std::streamsize>(text.size()));
        out.flush();
        if (!out) {
            if (error) {
                *error = "cannot write " + temp.string();
            }
            return false;
        }
    }
    fs::rename(temp, path, ec);
    if (ec) {
        if (error) {
            *error = "cannot replace " + path.string() + ": " + ec.message();
        }
        fs::remove(temp, ec);
        return false;
    }
    STOK_LOG_INFO(Scene, "saved {} ({} bytes)", path.string(), text.size());
    return true;
}

} // namespace

std::string saveSceneToString(World &world, const TypeRegistry &registry, const std::function<bool(const World &, Entity)> &include) {
    return saveScene(world, registry, include, entt::null);
}

bool saveSceneToFile(World &world, const TypeRegistry &registry, const std::filesystem::path &path, std::string *error,
                     const std::function<bool(const World &, Entity)> &include) {
    return writeFileAtomic(path, saveSceneToString(world, registry, include), error);
}

std::string savePrefabToString(World &world, const TypeRegistry &registry, Entity root) {
    return saveScene(world, registry, {}, root);
}

bool savePrefabToFile(World &world, const TypeRegistry &registry, Entity root, const std::filesystem::path &path, std::string *error) {
    return writeFileAtomic(path, savePrefabToString(world, registry, root), error);
}

bool instantiatePrefabFromString(World &world, const TypeRegistry &registry, std::string_view text, std::string_view source, Entity parent,
                                 Entity *root, std::string *error) {
    STOK_PROFILE_ZONE("instantiatePrefab");
    SceneLoadOptions options;
    options.freshIds = true;
    options.parent = parent;
    SceneLoadResult loaded;
    if (!loadSceneFromString(world, registry, text, source, options, &loaded, error)) {
        return false;
    }
    if (loaded.roots.size() != 1) {
        for (const Entity e : loaded.roots) {
            world.destroy(e);
        }
        const std::string message = "a prefab has exactly one root entity, this one has " + std::to_string(loaded.roots.size());
        if (error) {
            *error = std::string(source) + ": " + message;
        }
        STOK_LOG_ERROR(Scene, "{}: {}", source, message);
        return false;
    }
    if (root) {
        *root = loaded.roots.front();
    }
    return true;
}

bool instantiatePrefabFromFile(World &world, const TypeRegistry &registry, const std::filesystem::path &path, Entity parent, Entity *root,
                               std::string *error) {
    std::ifstream in(path, std::ios::binary);
    if (!in) {
        if (error) {
            *error = "cannot open " + path.string();
        }
        return false;
    }
    std::stringstream buffer;
    buffer << in.rdbuf();
    return instantiatePrefabFromString(world, registry, buffer.str(), path.string(), parent, root, error);
}

bool loadSceneFromString(World &world, const TypeRegistry &registry, std::string_view text, std::string_view source,
                         const SceneLoadOptions &options, SceneLoadResult *result, std::string *error) {
    STOK_PROFILE_ZONE("loadScene");
    const std::string where(source);
    std::vector<Entity> created;
    auto fail = [&](const std::string &message) {
        for (const Entity e : created) {
            world.destroy(e);
        }
        ++g_stats.loadFailures;
        if (error) {
            *error = where + ": " + message;
        }
        STOK_LOG_ERROR(Scene, "{}: {}", where, message);
        return false;
    };

    Json root;
    try {
        root = Json::parse(text);
    } catch (const Json::exception &e) {
        return fail(std::string("not valid JSON: ") + e.what());
    }
    if (!root.is_object() || !root.contains("format") || root["format"] != SCENE_FORMAT) {
        return fail(std::string("not a scene file (\"format\" must be \"") + SCENE_FORMAT + "\")");
    }
    if (!root.contains("version") || !root["version"].is_number_integer() || root["version"].get<int64_t>() != SCENE_VERSION) {
        return fail("unsupported scene version " + (root.contains("version") ? root["version"].dump() : std::string("(missing)")) +
                    ", this build reads version " + std::to_string(SCENE_VERSION));
    }
    if (!root.contains("entities") || !root["entities"].is_array()) {
        return fail("\"entities\" must be an array");
    }

    entt::registry &reg = world.registry();
    const Json &list = root["entities"];

    // 1. every entity, so that references can point anywhere
    std::unordered_map<Guid, Entity> byFileId;
    std::vector<Guid> fileIds;
    for (size_t i = 0; i < list.size(); ++i) {
        const Json &entry = list[i];
        const std::string label = "entity #" + std::to_string(i);
        if (!entry.is_object() || !entry.contains("id") || !entry["id"].is_string()) {
            return fail(label + ": missing \"id\"");
        }
        const std::optional<Guid> id = Guid::parse(entry["id"].get<std::string>());
        if (!id) {
            return fail(label + ": \"id\" is not 32 hex digits: " + entry["id"].dump());
        }
        if (byFileId.contains(*id)) {
            return fail("entity " + id->toString() + ": the id appears twice");
        }
        const Entity e = world.create();
        created.push_back(e);
        reg.emplace<IdComponent>(e, IdComponent{options.freshIds ? Guid::generate() : *id});
        byFileId.emplace(*id, e);
        fileIds.push_back(*id);
    }

    // 2. components
    SceneLoadResult loaded;
    std::unordered_set<std::string> warned;
    for (size_t i = 0; i < list.size(); ++i) {
        const Json &entry = list[i];
        const Entity e = created[i];
        const std::string label = "entity " + fileIds[i].toString();
        if (!entry.contains("components")) {
            continue;
        }
        if (!entry["components"].is_object()) {
            return fail(label + ": \"components\" must be an object");
        }
        for (const auto &[name, body] : entry["components"].items()) {
            if (name == ID_COMPONENT_NAME) {
                return fail(label + ": component 'Id' is not allowed, the entity's \"id\" is its identity");
            }
            const ComponentInfo *info = registry.find(name);
            if (!info) {
                UnknownComponents &unknown = reg.get_or_emplace<UnknownComponents>(e);
                unknown.byName[name] = body.dump();
                ++loaded.unknownComponents;
                if (warned.insert(name).second) {
                    STOK_LOG_WARN(Scene, "{}: unknown component '{}' is kept as it is (first seen on {})", where, name, label);
                }
                continue;
            }
            if (!body.is_object()) {
                return fail(label + ": component '" + name + "' must be an object");
            }
            info->add(reg, e);
            void *data = info->get(reg, e);
            for (const auto &[fieldName, value] : body.items()) {
                const FieldInfo *field = info->findField(fieldName);
                const std::string prefix = label + ": component '" + name + "': field '" + fieldName + "' ";
                if (!field) {
                    return fail(label + ": component '" + name + "' has no field '" + fieldName + "'");
                }
                std::string reason;
                const std::optional<FieldValue> parsed = jsonToValue(*field, value, byFileId, &reason);
                if (!parsed) {
                    return fail(prefix + reason);
                }
                if (!TypeRegistry::validate(*field, *parsed, &reason) || !field->set(data, *parsed, &reason)) {
                    return fail(prefix + reason);
                }
            }
        }
    }

    // 3. the hierarchy: children of one parent are linked last-to-first, because each new child becomes the first one
    struct Child {
        int64_t index;
        size_t position;
    };
    std::unordered_map<Entity, std::vector<Child>> children;
    std::vector<bool> hasParent(list.size(), false);
    for (size_t i = 0; i < list.size(); ++i) {
        const Json &entry = list[i];
        if (!entry.contains("parent")) {
            continue;
        }
        const std::string label = "entity " + fileIds[i].toString();
        const std::optional<Guid> parentId = entry["parent"].is_string() ? Guid::parse(entry["parent"].get<std::string>()) : std::nullopt;
        if (!parentId) {
            return fail(label + ": \"parent\" must be the 32 hex digits of an entity id");
        }
        const auto parent = byFileId.find(*parentId);
        if (parent == byFileId.end()) {
            return fail(label + ": \"parent\" " + parentId->toString() + " is not in the file");
        }
        if (entry.contains("index") && !entry["index"].is_number_integer()) {
            return fail(label + ": \"index\" must be an integer");
        }
        children[parent->second].push_back({entry.contains("index") ? entry["index"].get<int64_t>() : 0, i});
        hasParent[i] = true;
    }
    for (auto &[parent, kids] : children) {
        std::sort(kids.begin(), kids.end(), [](const Child &a, const Child &b) { return a.index != b.index ? a.index < b.index : a.position < b.position; });
        for (auto it = kids.rbegin(); it != kids.rend(); ++it) {
            if (!setParent(world, created[it->position], parent, false)) {
                return fail("entity " + fileIds[it->position].toString() + ": its parent chain makes a cycle");
            }
        }
    }
    for (size_t i = 0; i < list.size(); ++i) {
        loaded.entities.push_back(created[i]);
        if (!hasParent[i]) {
            loaded.roots.push_back(created[i]);
        }
    }
    if (options.parent != entt::null) {
        if (!world.valid(options.parent)) {
            return fail("the parent entity for the loaded roots is not alive");
        }
        for (auto it = loaded.roots.rbegin(); it != loaded.roots.rend(); ++it) {
            if (!setParent(world, *it, options.parent, false)) {
                return fail("cannot attach the loaded roots to the given parent");
            }
        }
    }

    ++g_stats.loads;
    g_stats.entitiesLoaded += static_cast<int64_t>(created.size());
    if (result) {
        *result = std::move(loaded);
    }
    return true;
}

bool loadSceneFromFile(World &world, const TypeRegistry &registry, const std::filesystem::path &path, const SceneLoadOptions &options,
                       SceneLoadResult *result, std::string *error) {
    std::ifstream in(path, std::ios::binary);
    if (!in) {
        ++g_stats.loadFailures;
        if (error) {
            *error = path.string() + ": cannot open the scene file";
        }
        return false;
    }
    std::stringstream buffer;
    buffer << in.rdbuf();
    const std::string text = buffer.str();
    const bool ok = loadSceneFromString(world, registry, text, path.string(), options, result, error);
    if (ok) {
        STOK_LOG_INFO(Scene, "loaded {} ({} entities)", path.string(), result ? result->entities.size() : 0);
    }
    return ok;
}

SceneStats sceneSerializationStats() {
    return g_stats;
}

void publishSceneSerializationStats(FrameStats &out) {
    out.setCounter("scene.file.saves", g_stats.saves);
    out.setCounter("scene.file.loads", g_stats.loads);
    out.setCounter("scene.file.load_failures", g_stats.loadFailures);
    out.setCounter("scene.file.entities_saved", g_stats.entitiesSaved);
    out.setCounter("scene.file.entities_loaded", g_stats.entitiesLoaded);
}

} // namespace stok
