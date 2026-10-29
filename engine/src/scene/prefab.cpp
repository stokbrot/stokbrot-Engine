#include "stok/scene/prefab.hpp"

#include "stok/core/log.hpp"
#include "stok/core/profile.hpp"

#include <nlohmann/json.hpp>

#include <functional>
#include <map>
#include <vector>

namespace stok {

namespace {

STOK_DEFINE_LOG_CATEGORY(PrefabLog, "prefab")

using Json = nlohmann::json;
constexpr const char *INSTANCE_COMPONENT = "PrefabInstance";

// One prefab document: the entities by their path ("" = root, "/0/2" = third child of the first child)
struct Doc {
    Json json;
    std::map<std::string, Json *> byPath;
    std::map<std::string, std::string> idToPath, pathToId;
};

bool parse(std::string_view text, Doc *out, std::string *error) {
    out->json = Json::parse(text, nullptr, false);
    if (out->json.is_discarded() || !out->json.is_object() || !out->json.contains("entities") || !out->json["entities"].is_array()) {
        if (error != nullptr) {
            *error = "not a prefab text";
        }
        return false;
    }
    Json &entities = out->json["entities"];
    std::map<std::string, Json *> byId;
    for (Json &entity : entities) {
        if (!entity.is_object() || !entity.contains("id") || !entity["id"].is_string() || !entity.contains("components")) {
            if (error != nullptr) {
                *error = "an entity without id or components";
            }
            return false;
        }
        byId[entity["id"].get<std::string>()] = &entity;
    }
    std::function<std::string(Json &, int)> pathOf = [&](Json &entity, int depth) -> std::string {
        if (!entity.contains("parent") || depth > 64) {
            return "";
        }
        const auto parent = byId.find(entity["parent"].get<std::string>());
        if (parent == byId.end()) {
            return "";
        }
        return pathOf(*parent->second, depth + 1) + "/" + std::to_string(entity.value("index", int64_t{0}));
    };
    for (Json &entity : entities) {
        const std::string path = pathOf(entity, 0);
        const std::string id = entity["id"].get<std::string>();
        out->byPath[path] = &entity;
        out->idToPath[id] = path;
        out->pathToId[path] = id;
    }
    if (out->byPath.find("") == out->byPath.end()) {
        if (error != nullptr) {
            *error = "no root entity";
        }
        return false;
    }
    return true;
}

// Entity references are ids; compare and copy them by path ("@" + path) so two documents with different ids agree
Json toPaths(const Json &value, const std::map<std::string, std::string> &idToPath) {
    if (value.is_string()) {
        const auto it = idToPath.find(value.get<std::string>());
        return it != idToPath.end() ? Json("@" + it->second) : value;
    }
    if (value.is_array()) {
        Json out = Json::array();
        for (const Json &item : value) {
            out.push_back(toPaths(item, idToPath));
        }
        return out;
    }
    if (value.is_object()) {
        Json out = Json::object();
        for (const auto &[key, item] : value.items()) {
            out[key] = toPaths(item, idToPath);
        }
        return out;
    }
    return value;
}

Json fromPaths(const Json &value, const std::map<std::string, std::string> &pathToId) {
    if (value.is_string()) {
        const std::string text = value.get<std::string>();
        if (!text.empty() && text[0] == '@') {
            const auto it = pathToId.find(text.substr(1));
            if (it != pathToId.end()) {
                return Json(it->second);
            }
        }
        return value;
    }
    if (value.is_array()) {
        Json out = Json::array();
        for (const Json &item : value) {
            out.push_back(fromPaths(item, pathToId));
        }
        return out;
    }
    if (value.is_object()) {
        Json out = Json::object();
        for (const auto &[key, item] : value.items()) {
            out[key] = fromPaths(item, pathToId);
        }
        return out;
    }
    return value;
}

// Counts the overrides of `instance` over `base`; with `target` also writes them there
int diff(Doc &base, Doc &instance, Doc *target) {
    int overrides = 0;
    for (auto &[path, instEntity] : instance.byPath) {
        const auto baseIt = base.byPath.find(path);
        if (baseIt == base.byPath.end()) {
            continue; // a child the instance added
        }
        Json *targetEntity = nullptr;
        if (target != nullptr) {
            const auto t = target->byPath.find(path);
            if (t == target->byPath.end()) {
                continue; // the new prefab dropped this child
            }
            targetEntity = t->second;
        }
        const Json &baseComponents = (*baseIt->second)["components"];
        const Json &instComponents = (*instEntity)["components"];
        for (const auto &[component, fields] : instComponents.items()) {
            if (component == INSTANCE_COMPONENT) {
                continue;
            }
            const bool existed = baseComponents.contains(component);
            for (const auto &[field, value] : fields.items()) {
                const Json now = toPaths(value, instance.idToPath);
                const bool same = existed && baseComponents[component].contains(field) &&
                                  toPaths(baseComponents[component][field], base.idToPath) == now;
                if (same) {
                    continue;
                }
                ++overrides;
                if (targetEntity != nullptr) {
                    (*targetEntity)["components"][component][field] = fromPaths(now, target->pathToId);
                }
            }
            if (fields.empty() && !existed) {
                ++overrides;
                if (targetEntity != nullptr) {
                    (*targetEntity)["components"][component] = Json::object();
                }
            }
        }
        std::vector<std::string> removed;
        for (const auto &[component, fields] : baseComponents.items()) {
            if (!instComponents.contains(component)) {
                removed.push_back(component);
            }
        }
        for (const std::string &component : removed) {
            ++overrides;
            if (targetEntity != nullptr) {
                (*targetEntity)["components"].erase(component);
            }
        }
    }
    return overrides;
}

} // namespace

std::string mergePrefabOverrides(std::string_view oldPrefab, std::string_view newPrefab, std::string_view instance, std::string *error) {
    STOK_PROFILE_ZONE("mergePrefabOverrides");
    Doc base, fresh, inst;
    if (!parse(oldPrefab, &base, error) || !parse(newPrefab, &fresh, error) || !parse(instance, &inst, error)) {
        return {};
    }
    const int overrides = diff(base, inst, &fresh);
    STOK_LOG_INFO(PrefabLog, "merged a prefab update: {} overrides kept", overrides);
    return fresh.json.dump(2) + "\n";
}

std::string setPrefabInstanceSource(std::string_view prefabText, std::string_view source, std::string *error) {
    Doc doc;
    if (!parse(prefabText, &doc, error)) {
        return {};
    }
    Json &components = (*doc.byPath[""])["components"];
    if (source.empty()) {
        components.erase(INSTANCE_COMPONENT);
    } else {
        components[INSTANCE_COMPONENT] = Json{{"source", std::string(source)}};
    }
    return doc.json.dump(2) + "\n";
}

int countPrefabOverrides(std::string_view oldPrefab, std::string_view instance) {
    Doc base, inst;
    std::string error;
    if (!parse(oldPrefab, &base, &error) || !parse(instance, &inst, &error)) {
        return -1;
    }
    return diff(base, inst, nullptr);
}

} // namespace stok
