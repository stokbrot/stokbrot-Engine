#include "scene_editing.hpp"

#include "stok/core/frame_stats.hpp"
#include "stok/core/guid.hpp"
#include "stok/core/log.hpp"
#include "stok/core/profile.hpp"
#include "stok/scene/components.hpp"
#include "stok/scene/prefab.hpp"
#include "stok/scene/serialization.hpp"
#include "stok/scene/transform.hpp"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <cctype>
#include <fstream>
#include <iterator>

STOK_DECLARE_LOG_CATEGORY(Editor)

namespace stok::editor {

namespace {

void fail(std::string *error, std::string text) {
    if (error) {
        *error = std::move(text);
    }
}

} // namespace

Entity SceneEditing::selected() const {
    for (auto it = selection_.rbegin(); it != selection_.rend(); ++it) {
        if (world_.valid(*it)) {
            return *it;
        }
    }
    return entt::null;
}

void SceneEditing::select(Entity entity) {
    selection_.clear();
    gestureGroup_ = 0;
    if (world_.valid(entity)) {
        selection_.push_back(entity);
    }
}

std::vector<Entity> SceneEditing::selection() const {
    std::vector<Entity> out;
    for (const Entity entity : selection_) {
        if (world_.valid(entity)) {
            out.push_back(entity);
        }
    }
    return out;
}

bool SceneEditing::isSelected(Entity entity) const {
    return world_.valid(entity) &&
           std::find(selection_.begin(), selection_.end(), entity) != selection_.end();
}

void SceneEditing::addToSelection(Entity entity) {
    if (!world_.valid(entity)) {
        return;
    }
    gestureGroup_ = 0;
    selection_.erase(std::remove(selection_.begin(), selection_.end(), entity), selection_.end());
    selection_.push_back(entity); // the primary one
}

void SceneEditing::toggleSelect(Entity entity) {
    if (isSelected(entity)) {
        gestureGroup_ = 0;
        selection_.erase(std::remove(selection_.begin(), selection_.end(), entity), selection_.end());
    } else {
        addToSelection(entity);
    }
}

void SceneEditing::setSelection(const std::vector<Entity> &entities) {
    selection_.clear();
    gestureGroup_ = 0;
    for (const Entity entity : entities) {
        if (world_.valid(entity) && !isSelected(entity)) {
            selection_.push_back(entity);
        }
    }
}

std::vector<Entity> SceneEditing::selectedRoots() const {
    const std::vector<Entity> all = selection();
    std::vector<Entity> roots;
    for (const Entity entity : all) {
        bool covered = false;
        for (const Entity other : all) {
            if (other != entity && isDescendantOf(world_, entity, other)) {
                covered = true;
                break;
            }
        }
        if (!covered) {
            roots.push_back(entity);
        }
    }
    return roots;
}

void SceneEditing::beginEditGroup() {
    if (gestureGroup_ == 0) {
        gestureGroup_ = ++groupCounter_;
    }
    activeGroup_ = gestureGroup_;
}

void SceneEditing::setFieldOnSelection(std::string_view component, std::string_view field,
                                       const FieldValue &value, std::string *error) {
    const ComponentInfo *info = types_.find(component);
    beginEditGroup();
    for (const Entity entity : selection()) {
        if (info && info->has(world_.registry(), entity)) {
            setField(entity, component, field, value, error);
        }
    }
    endEditGroup();
}

size_t SceneEditing::destroySelection() {
    const std::vector<Entity> all = selection();
    if (all.empty()) {
        return 0;
    }
    recorded([&] {
        for (const Entity entity : all) {
            destroyEntityNow(entity); // a child that went with its parent is dead already and skipped
        }
        selection_.clear();
        return true;
    });
    STOK_LOG_INFO(Editor, "deleted {} selected entities", all.size());
    return all.size();
}

std::vector<Entity> SceneEditing::duplicateSelection() {
    std::vector<Entity> copies;
    const std::vector<Entity> roots = selectedRoots();
    if (roots.empty()) {
        return copies;
    }
    recorded([&] {
        for (const Entity root : roots) {
            if (const Entity copy = duplicateNow(root); copy != entt::null) {
                copies.push_back(copy);
            }
        }
        setSelection(copies);
        return !copies.empty();
    });
    STOK_LOG_INFO(Editor, "duplicated {} selected entities", copies.size());
    return copies;
}

std::string SceneEditing::copySelection() {
    STOK_PROFILE_ZONE("copy selection");
    nlohmann::json out;
    out["format"] = "stokbrot-clipboard";
    out["version"] = 1;
    out["prefabs"] = nlohmann::json::array();
    for (const Entity root : selectedRoots()) {
        const nlohmann::json prefab =
            nlohmann::json::parse(savePrefabToString(world_, types_, root), nullptr, false);
        if (!prefab.is_discarded()) {
            out["prefabs"].push_back(prefab);
        }
    }
    if (out["prefabs"].empty()) {
        return {};
    }
    ++copied_;
    return out.dump();
}

std::vector<Entity> SceneEditing::paste(std::string_view text, std::string *error) {
    STOK_PROFILE_ZONE("paste");
    std::vector<Entity> made;
    const nlohmann::json clip = nlohmann::json::parse(text, nullptr, false);
    if (clip.is_discarded() || !clip.is_object() || clip.value("format", "") != "stokbrot-clipboard" ||
        !clip.contains("prefabs") || !clip["prefabs"].is_array() || clip["prefabs"].empty()) {
        fail(error, "the clipboard does not hold copied entities");
        return made;
    }
    std::string problem;
    recorded([&] {
        for (const nlohmann::json &prefab : clip["prefabs"]) {
            Entity root = entt::null;
            if (!instantiatePrefabFromString(world_, types_, prefab.dump(), "clipboard", entt::null,
                                             &root, &problem)) {
                for (const Entity entity : made) {
                    world_.destroy(entity); // nothing of a refused paste stays
                }
                made.clear();
                return false;
            }
            made.push_back(root);
        }
        setSelection(made);
        return true;
    });
    if (made.empty()) {
        fail(error, problem);
        return made;
    }
    ++pasted_;
    STOK_LOG_INFO(Editor, "pasted {} entities", made.size());
    return made;
}

std::string SceneEditing::label(Entity entity) const {
    if (const Name *name = world_.registry().try_get<Name>(entity); name && !name->value.empty()) {
        return name->value;
    }
    return "Entity " + std::to_string(static_cast<uint32_t>(entt::to_integral(entity)));
}

std::vector<HierarchyRow> SceneEditing::rows() const {
    STOK_PROFILE_ZONE("hierarchy rows");
    std::vector<HierarchyRow> out;
    // an explicit stack, so a deep tree cannot overflow the call stack
    struct Item {
        Entity entity;
        int depth;
    };
    std::vector<Item> stack;
    std::vector<Entity> roots;
    for (const Entity entity : world_.registry().view<entt::entity>()) {
        if (parentOf(world_, entity) == entt::null) {
            roots.push_back(entity);
        }
    }
    std::sort(roots.begin(), roots.end(), [](Entity x, Entity y) {
        return entt::to_integral(x) < entt::to_integral(y);
    }); // creation order (the registry view runs backwards)
    for (auto root = roots.rbegin(); root != roots.rend(); ++root) {
        stack.push_back({*root, 0});
    }
    while (!stack.empty()) {
        const Item item = stack.back();
        stack.pop_back();
        out.push_back({item.entity, item.depth, label(item.entity)});
        const std::vector<Entity> children = childrenOf(world_, item.entity);
        for (auto child = children.rbegin(); child != children.rend(); ++child) {
            stack.push_back({*child, item.depth + 1});
        }
    }
    return out;
}

Entity SceneEditing::createEntity(std::string name, Entity parent) {
    Entity entity = entt::null;
    recorded([&] {
        entity = createEntityNow(std::move(name), parent);
        return true;
    });
    return entity;
}

Entity SceneEditing::createPrimitive(std::string name, const Guid &model, Entity parent,
                                     bool solid, bool sphere, bool plane) {
    Entity entity = entt::null;
    recorded([&] {
        entity = createEntityNow(std::move(name), parent);
        world_.registry().emplace<MeshRenderer>(entity, MeshRenderer{model});
        if (solid) {
            Collider collider;
            if (sphere) {
                collider.shape = ColliderShape::Sphere;
            } else if (plane) {
                collider.halfExtents = {5.0f, 0.05f, 5.0f}; // the plane is 10 x 10 m
            }
            world_.registry().emplace<Collider>(entity, collider);
        }
        return true;
    });
    STOK_LOG_INFO(Editor, "created primitive {}", label(entity));
    return entity;
}

const char *presetName(EntityPreset preset) {
    switch (preset) {
    case EntityPreset::Empty: return "Empty";
    case EntityPreset::Camera: return "Camera";
    case EntityPreset::DirectionalLight: return "Directional Light";
    case EntityPreset::PointLight: return "Point Light";
    case EntityPreset::SpotLight: return "Spot Light";
    case EntityPreset::Player: return "Player";
    }
    return "Entity";
}

Entity SceneEditing::createPreset(EntityPreset preset, Entity parent) {
    Entity entity = entt::null;
    recorded([&] {
        entt::registry &reg = world_.registry();
        entity = createEntityNow(presetName(preset), parent);
        switch (preset) {
        case EntityPreset::Empty:
            break;
        case EntityPreset::Camera:
            reg.emplace<CameraComponent>(entity);
            reg.get<Transform>(entity).position = {0.0f, 2.0f, 5.0f};
            break;
        case EntityPreset::DirectionalLight: {
            LightComponent light;
            light.kind = LightKind::Directional;
            light.intensity = 3.0f;
            light.castsShadows = true;
            reg.emplace<LightComponent>(entity, light);
            Transform &t = reg.get<Transform>(entity);
            t.position = {0.0f, 10.0f, 0.0f};
            t.rotation = glm::angleAxis(glm::radians(-45.0f), glm::vec3(1.0f, 0.0f, 0.0f));
            break;
        }
        case EntityPreset::PointLight: {
            LightComponent light;
            light.kind = LightKind::Point;
            light.intensity = 20.0f;
            light.range = 10.0f;
            reg.emplace<LightComponent>(entity, light);
            reg.get<Transform>(entity).position = {0.0f, 2.5f, 0.0f};
            break;
        }
        case EntityPreset::SpotLight: {
            LightComponent light;
            light.kind = LightKind::Spot;
            light.intensity = 40.0f;
            light.range = 15.0f;
            reg.emplace<LightComponent>(entity, light);
            Transform &t = reg.get<Transform>(entity);
            t.position = {0.0f, 4.0f, 0.0f};
            t.rotation = glm::angleAxis(glm::radians(-90.0f), glm::vec3(1.0f, 0.0f, 0.0f));
            break;
        }
        case EntityPreset::Player: {
            reg.emplace<CharacterController>(entity).playerControlled = true;
            // The camera rig writes the world pose of the camera, so it is a root, not a child.
            const Entity eye = createEntityNow("Player Camera", entt::null);
            reg.emplace<CameraComponent>(eye);
            reg.emplace<PlayerCamera>(eye);
            reg.get<Transform>(eye).position = {0.0f, 1.6f, 0.0f};
            for (const Entity other : reg.view<CameraComponent>()) {
                if (other != eye) {
                    reg.get<CameraComponent>(other).active = false;
                }
            }
            break;
        }
        }
        return true;
    });
    STOK_LOG_INFO(Editor, "created {}", label(entity));
    return entity;
}

Entity SceneEditing::duplicate(Entity entity) {
    if (!world_.valid(entity)) {
        return entt::null;
    }
    Entity copy = entt::null;
    recorded([&] {
        copy = duplicateNow(entity);
        if (copy == entt::null) {
            return false;
        }
        select(copy);
        return true;
    });
    if (copy != entt::null) {
        STOK_LOG_INFO(Editor, "duplicated {}", label(entity));
    }
    return copy;
}

Entity SceneEditing::duplicateNow(Entity entity) {
    const std::string text = savePrefabToString(world_, types_, entity);
    const Entity parent = parentOf(world_, entity);
    Entity copy = entt::null;
    std::string error;
    if (!instantiatePrefabFromString(world_, types_, text, "duplicate", parent, &copy, &error)) {
        STOK_LOG_ERROR(Editor, "duplicate failed: {}", error);
        return entt::null;
    }
    types_.setField(world_.registry(), copy, "Name", "value", FieldValue{label(entity) + " (copy)"},
                    nullptr);
    return copy;
}

// ---- Task 13.5: prefabs (decision 128) ----

namespace {

bool readTextFile(const std::filesystem::path &path, std::string *out) {
    std::ifstream in(path, std::ios::binary);
    if (!in) {
        return false;
    }
    out->assign(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
    return true;
}

bool writeTextFile(const std::filesystem::path &path, const std::string &text) {
    std::error_code ec;
    std::filesystem::create_directories(path.parent_path(), ec);
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    out.write(text.data(), static_cast<std::streamsize>(text.size()));
    return static_cast<bool>(out);
}

} // namespace

std::filesystem::path SceneEditing::prefabPath(std::string_view source) const {
    constexpr std::string_view PREFIX = "project://";
    if (source.substr(0, PREFIX.size()) != PREFIX || projectRoot_.empty()) {
        return {};
    }
    return projectRoot_ / std::string(source.substr(PREFIX.size()));
}

std::string SceneEditing::prefabSource(Entity entity) const {
    if (entity == entt::null || !world_.registry().valid(entity)) {
        return {};
    }
    const PrefabInstance *instance = world_.registry().try_get<PrefabInstance>(entity);
    return instance != nullptr ? instance->source : std::string();
}

bool SceneEditing::addPrefabInstanceNow(Entity entity, std::string_view source) {
    world_.registry().emplace_or_replace<PrefabInstance>(entity, PrefabInstance{std::string(source)});
    return true;
}

int SceneEditing::prefabOverrides(Entity instance) const {
    const std::string source = prefabSource(instance);
    std::string old;
    if (source.empty() || !readTextFile(prefabPath(source), &old)) {
        return 0;
    }
    return std::max(0, countPrefabOverrides(old, savePrefabToString(const_cast<World &>(world_), types_, instance)));
}

bool SceneEditing::createPrefab(Entity entity, std::string_view name, std::string *error) {
    STOK_PROFILE_ZONE("create prefab");
    if (entity == entt::null || !world_.registry().valid(entity)) {
        fail(error, "no entity to make a prefab of");
        return false;
    }
    if (!prefabSource(entity).empty()) {
        fail(error, "the entity is an instance of a prefab already");
        return false;
    }
    std::string clean;
    for (const char c : name) {
        clean += (std::isalnum(static_cast<unsigned char>(c)) || c == '_' || c == '-') ? c : '_';
    }
    if (clean.empty()) {
        fail(error, "the prefab needs a name");
        return false;
    }
    const std::string source = "project://assets/" + clean + ".prefab";
    const std::filesystem::path path = prefabPath(source);
    std::error_code ec;
    if (path.empty() || std::filesystem::exists(path, ec)) {
        fail(error, path.empty() ? "no project folder" : "assets/" + clean + ".prefab exists already");
        return false;
    }
    std::string problem;
    const std::string text = setPrefabInstanceSource(savePrefabToString(world_, types_, entity), "", &problem);
    if (text.empty() || !writeTextFile(path, text)) {
        fail(error, text.empty() ? problem : "cannot write " + path.string());
        return false;
    }
    recorded([&] { return addPrefabInstanceNow(entity, source); });
    ++prefabsCreated_;
    STOK_LOG_INFO(Editor, "created prefab {} from {}", source, label(entity));
    return true;
}

Entity SceneEditing::placePrefab(std::string_view source, const glm::vec3 &position, Entity parent, std::string *error) {
    STOK_PROFILE_ZONE("place prefab");
    std::string text, problem;
    if (!readTextFile(prefabPath(source), &text)) {
        fail(error, "cannot read " + std::string(source));
        return entt::null;
    }
    text = setPrefabInstanceSource(text, source, &problem);
    Entity root = entt::null;
    recorded([&] {
        if (text.empty() || !instantiatePrefabFromString(world_, types_, text, source, parent, &root, &problem)) {
            return false;
        }
        types_.setField(world_.registry(), root, "Transform", "position", FieldValue{position}, nullptr);
        select(root);
        return true;
    });
    if (root == entt::null) {
        fail(error, problem);
        return entt::null;
    }
    ++prefabsPlaced_;
    STOK_LOG_INFO(Editor, "placed prefab {}", source);
    return root;
}

bool SceneEditing::applyPrefab(Entity instance, std::string *error) {
    STOK_PROFILE_ZONE("apply prefab");
    const std::string source = prefabSource(instance);
    if (source.empty()) {
        fail(error, "the entity is not the root of a prefab instance");
        return false;
    }
    const std::filesystem::path path = prefabPath(source);
    std::string oldText, problem;
    if (!readTextFile(path, &oldText)) {
        fail(error, "cannot read " + source);
        return false;
    }
    const std::string newText = setPrefabInstanceSource(savePrefabToString(world_, types_, instance), "", &problem);
    if (newText.empty()) {
        fail(error, problem);
        return false;
    }
    std::vector<Entity> others;
    for (const auto [entity, component] : world_.registry().view<PrefabInstance>().each()) {
        if (entity != instance && component.source == source) {
            others.push_back(entity);
        }
    }
    // merge everything first: nothing changes when one instance cannot be merged
    std::vector<std::pair<Entity, std::string>> merged;
    for (const Entity other : others) {
        std::string text = mergePrefabOverrides(oldText, newText, savePrefabToString(world_, types_, other), &problem);
        text = text.empty() ? text : setPrefabInstanceSource(text, source, &problem);
        if (text.empty()) {
            fail(error, problem);
            return false;
        }
        merged.emplace_back(other, std::move(text));
    }
    if (!writeTextFile(path, newText)) {
        fail(error, "cannot write " + path.string());
        return false;
    }
    recorded([&] {
        for (auto &[other, text] : merged) {
            const bool wasSelected = isSelected(other);
            const Entity parent = parentOf(world_, other);
            const Transform *oldTransform = world_.registry().try_get<Transform>(other);
            const glm::vec3 oldPosition = oldTransform != nullptr ? oldTransform->position : glm::vec3(0.0f);
            Entity fresh = entt::null;
            if (!instantiatePrefabFromString(world_, types_, text, source, parent, &fresh, &problem)) {
                STOK_LOG_ERROR(Editor, "apply prefab: {}", problem);
                continue;
            }
            destroyEntityNow(other);
            // where an instance stands is never taken from the prefab: the applied root was moved to wherever it was edited
            types_.setField(world_.registry(), fresh, "Transform", "position", FieldValue{oldPosition}, nullptr);
            if (wasSelected) {
                addToSelection(fresh);
            }
            ++prefabInstancesUpdated_;
        }
        return true;
    });
    ++prefabsApplied_;
    STOK_LOG_INFO(Editor, "applied {} to {} other instances", source, merged.size());
    return true;
}

bool SceneEditing::unpackPrefab(Entity instance, std::string *error) {
    if (prefabSource(instance).empty()) {
        fail(error, "the entity is not the root of a prefab instance");
        return false;
    }
    recorded([&] {
        world_.registry().remove<PrefabInstance>(instance);
        return true;
    });
    ++prefabsUnpacked_;
    return true;
}

Entity SceneEditing::createEntityNow(std::string name, Entity parent) {
    const Entity entity = world_.create();
    entt::registry &reg = world_.registry();
    reg.emplace<IdComponent>(entity, IdComponent{Guid::generate()});
    reg.emplace<Name>(entity, Name{std::move(name)});
    reg.emplace<Transform>(entity);
    if (parent != entt::null && world_.valid(parent)) {
        setParent(world_, entity, parent);
    }
    ++created_;
    return entity;
}

bool SceneEditing::reparent(Entity child, Entity parent, std::string *error) {
    return recorded([&] { return reparentNow(child, parent, error); });
}

bool SceneEditing::reparentNow(Entity child, Entity parent, std::string *error) {
    if (!world_.valid(child) || (parent != entt::null && !world_.valid(parent))) {
        fail(error, "the entity does not exist");
        return false;
    }
    if (parentOf(world_, child) == parent) {
        return true; // already there
    }
    if (parent != entt::null &&
        (parent == child ||
         isDescendantOf(world_, parent,
                        child))) { // checked here: setParent would log an error for it
        fail(error, "an entity cannot become a child of itself or of one of its own children");
        return false;
    }
    if (!setParent(world_, child, parent)) {
        fail(error, "an entity cannot become a child of itself or of one of its own children");
        return false;
    }
    ++reparented_;
    return true;
}

bool SceneEditing::destroyEntity(Entity entity) {
    return recorded([&] { return destroyEntityNow(entity); });
}

bool SceneEditing::destroyEntityNow(Entity entity) {
    if (!world_.valid(entity)) {
        return false;
    }
    world_.destroy(entity); // the children go with it
    ++destroyed_;
    return true;
}

const ComponentInfo *SceneEditing::componentFor(Entity entity, std::string_view component,
                                                std::string *error) const {
    if (!world_.valid(entity)) {
        fail(error, "the entity does not exist");
        return nullptr;
    }
    const ComponentInfo *info = types_.find(component);
    if (!info) {
        fail(error, "unknown component '" + std::string(component) + "'");
    }
    return info;
}

bool SceneEditing::setField(Entity entity, std::string_view component, std::string_view field,
                            const FieldValue &value, std::string *error) {
    STOK_PROFILE_ZONE("inspector set field");
    const ComponentInfo *info = types_.find(component);
    const FieldInfo *fieldInfo = nullptr;
    if (info) {
        for (const FieldInfo &candidate : info->fields) {
            if (candidate.name == field) {
                fieldInfo = &candidate;
            }
        }
    }
    // an entity reference holds a handle, which does not survive a restore of the scene text: that
    // edit is a structural one
    if (fieldInfo && fieldInfo->type == FieldType::EntityRef) {
        const bool done = recorded([&] {
            return types_.setField(world_.registry(), entity, component, field, value, error);
        });
        done ? ++edits_ : ++refused_;
        return done;
    }
    const std::optional<FieldValue> before =
        types_.getField(world_.registry(), entity, component, field, nullptr);
    if (!types_.setField(world_.registry(), entity, component, field, value, error)) {
        ++refused_;
        return false;
    }
    ++edits_;
    if (!recording_) {
        return true;
    }
    ++revision_;
    const IdComponent *id = world_.registry().try_get<IdComponent>(entity);
    const std::optional<FieldValue> after =
        types_.getField(world_.registry(), entity, component, field, nullptr);
    if (!before || !after || !id) {
        return true; // cannot be undone by name; entities made by the editor and loaded from a file
                     // always have an id
    }
    if (cursor_ == history_.size() && !history_.empty()) {
        for (size_t i = history_.size(); i-- > 0;) {
            Command &last = history_[i];
            if (last.open && last.entity == id->guid && last.component == component &&
                last.field == field && last.group == activeGroup_) {
                last.after = *after; // the same drag: one entry
                return true;
            }
            if (activeGroup_ == 0 || last.group != activeGroup_) {
                break; // only the entries of the current group can absorb the edit
            }
        }
    }
    Command command;
    command.group = activeGroup_;
    command.entity = id->guid;
    command.component = std::string(component);
    command.field = std::string(field);
    command.before = *before;
    command.after = *after;
    command.open = true;
    push(std::move(command));
    return true;
}

bool SceneEditing::addComponent(Entity entity, std::string_view component, std::string *error) {
    return recorded([&] { return addComponentNow(entity, component, error); });
}

bool SceneEditing::addComponentNow(Entity entity, std::string_view component, std::string *error) {
    const ComponentInfo *info = componentFor(entity, component, error);
    if (!info) {
        return false;
    }
    if (info->name == "Id") {
        fail(error, "the Id of an entity is made when it is created");
        return false;
    }
    if (info->has(world_.registry(), entity)) {
        fail(error, "the entity has '" + info->name + "' already");
        return false;
    }
    info->add(world_.registry(), entity);
    ++added_;
    return true;
}

bool SceneEditing::removeComponent(Entity entity, std::string_view component, std::string *error) {
    return recorded([&] { return removeComponentNow(entity, component, error); });
}

bool SceneEditing::removeComponentNow(Entity entity, std::string_view component,
                                      std::string *error) {
    const ComponentInfo *info = componentFor(entity, component, error);
    if (!info) {
        return false;
    }
    if (info->name == "Id") {
        fail(error, "the Id of an entity cannot be removed");
        return false;
    }
    if (!info->has(world_.registry(), entity)) {
        fail(error, "the entity has no '" + info->name + "'");
        return false;
    }
    info->remove(world_.registry(), entity);
    ++removed_;
    return true;
}

Guid SceneEditing::selectedId() const {
    const Entity entity = selected();
    if (entity != entt::null) {
        if (const IdComponent *id = world_.registry().try_get<IdComponent>(entity)) {
            return id->guid;
        }
    }
    return Guid{};
}

Entity SceneEditing::findById(const Guid &id) const {
    if (id.isNull()) {
        return entt::null;
    }
    for (auto [entity, component] : world_.registry().view<IdComponent>().each()) {
        if (component.guid == id) {
            return entity;
        }
    }
    return entt::null;
}

void SceneEditing::push(Command command) {
    constexpr size_t MAX_HISTORY = 256;
    history_.resize(cursor_); // a new change ends the redo stack
    history_.push_back(std::move(command));
    if (history_.size() > MAX_HISTORY) {
        history_.erase(history_.begin());
    }
    cursor_ = history_.size();
}

template <typename F>
bool SceneEditing::recorded(F &&change) {
    if (!recording_) {
        return change();
    }
    Command command;
    command.textBefore = saveSceneToString(world_, types_);
    command.selectedBefore = selectedId();
    if (!change()) {
        return false;
    }
    command.textAfter = saveSceneToString(world_, types_);
    if (command.textAfter != command.textBefore) {
        command.selectedAfter = selectedId();
        push(std::move(command));
        ++revision_;
    }
    return true;
}

void SceneEditing::restore(const std::string &text, const Guid &selected) {
    STOK_PROFILE_ZONE("undo restore scene");
    std::vector<Entity> roots;
    for (const Entity entity : world_.registry().view<entt::entity>()) {
        if (parentOf(world_, entity) == entt::null) {
            roots.push_back(entity);
        }
    }
    for (const Entity root : roots) {
        world_.destroy(root);
    }
    std::string error;
    if (!loadSceneFromString(world_, types_, text, "undo history", {}, nullptr, &error)) {
        STOK_LOG_ERROR(Editor, "undo could not restore the scene: {}", error);
    }
    selection_.clear();
    if (const Entity again = findById(selected); again != entt::null) {
        selection_.push_back(again);
    }
}

bool SceneEditing::undo() {
    if (!canUndo()) {
        return false;
    }
    const int64_t group = history_[cursor_ - 1].group;
    undoOne();
    while (group != 0 && cursor_ > 0 && history_[cursor_ - 1].group == group) {
        undoOne(); // the other entities of one multi-entity edit
    }
    ++undone_;
    return true;
}

void SceneEditing::undoOne() {
    STOK_PROFILE_ZONE("undo");
    Command &command = history_[cursor_ - 1];
    if (command.entity.isNull()) {
        restore(command.textBefore, command.selectedBefore);
    } else {
        const Entity entity = findById(command.entity);
        std::string error;
        if (entity == entt::null || !types_.setField(world_.registry(), entity, command.component,
                                                     command.field, command.before, &error)) {
            STOK_LOG_ERROR(Editor, "undo of {}.{} failed: {}", command.component, command.field,
                           error);
        }
    }
    command.open = false;
    --cursor_;
    ++revision_;
}

bool SceneEditing::redo() {
    if (!canRedo()) {
        return false;
    }
    const int64_t group = history_[cursor_].group;
    redoOne();
    while (group != 0 && cursor_ < history_.size() && history_[cursor_].group == group) {
        redoOne();
    }
    ++redone_;
    return true;
}

void SceneEditing::redoOne() {
    STOK_PROFILE_ZONE("redo");
    Command &command = history_[cursor_];
    if (command.entity.isNull()) {
        restore(command.textAfter, command.selectedAfter);
    } else {
        const Entity entity = findById(command.entity);
        std::string error;
        if (entity == entt::null || !types_.setField(world_.registry(), entity, command.component,
                                                     command.field, command.after, &error)) {
            STOK_LOG_ERROR(Editor, "redo of {}.{} failed: {}", command.component, command.field,
                           error);
        }
    }
    ++cursor_;
    ++revision_;
}

void SceneEditing::endGesture() {
    gestureGroup_ = 0;
    if (history_.empty()) {
        return;
    }
    const int64_t group = history_.back().group;
    for (size_t i = history_.size(); i-- > 0 && (i + 1 == history_.size() || (group != 0 && history_[i].group == group));) {
        history_[i].open = false;
    }
}

void SceneEditing::clearAll() {
    std::vector<Entity> roots;
    for (const Entity entity : world_.registry().view<entt::entity>()) {
        if (parentOf(world_, entity) == entt::null) {
            roots.push_back(entity);
        }
    }
    for (const Entity root : roots) {
        world_.destroy(root);
    }
    selection_.clear();
    clearHistory();
}

void SceneEditing::clearHistory() {
    history_.clear();
    cursor_ = 0;
}

void SceneEditing::publishStats(FrameStats &stats) const {
    stats.setCounter("editor.selection.count", static_cast<int64_t>(selection().size()));
    stats.setCounter("editor.prefab.created", prefabsCreated_);
    stats.setCounter("editor.prefab.placed", prefabsPlaced_);
    stats.setCounter("editor.prefab.applied", prefabsApplied_);
    stats.setCounter("editor.prefab.instances_updated", prefabInstancesUpdated_);
    stats.setCounter("editor.prefab.unpacked", prefabsUnpacked_);
    stats.setCounter("editor.clipboard.copies", copied_);
    stats.setCounter("editor.clipboard.pastes", pasted_);
    stats.setCounter("editor.edits", edits_);
    stats.setCounter("editor.edits.refused", refused_);
    stats.setCounter("editor.entities.created", created_);
    stats.setCounter("editor.entities.destroyed", destroyed_);
    stats.setCounter("editor.components.added", added_);
    stats.setCounter("editor.components.removed", removed_);
    stats.setCounter("editor.entities.reparented", reparented_);
    stats.setCounter("editor.undo.steps", static_cast<int64_t>(history_.size()));
    stats.setCounter("editor.undo.undone", undone_);
    stats.setCounter("editor.undo.redone", redone_);
}

} // namespace stok::editor
