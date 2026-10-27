#include "scene_editing.hpp"

#include "stok/core/frame_stats.hpp"
#include "stok/core/guid.hpp"
#include "stok/core/log.hpp"
#include "stok/core/profile.hpp"
#include "stok/scene/components.hpp"
#include "stok/scene/serialization.hpp"
#include "stok/scene/transform.hpp"

#include <algorithm>

STOK_DECLARE_LOG_CATEGORY(Editor)

namespace stok::editor {

namespace {

void fail(std::string *error, std::string text) {
    if (error) {
        *error = std::move(text);
    }
}

} // namespace

void SceneEditing::select(Entity entity) {
    selected_ = world_.valid(entity) ? entity : Entity{entt::null};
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

Entity SceneEditing::createPrimitive(std::string name, const Guid &model, Entity parent) {
    Entity entity = entt::null;
    recorded([&] {
        entity = createEntityNow(std::move(name), parent);
        world_.registry().emplace<MeshRenderer>(entity, MeshRenderer{model});
        return true;
    });
    STOK_LOG_INFO(Editor, "created primitive {}", label(entity));
    return entity;
}

Entity SceneEditing::duplicate(Entity entity) {
    if (!world_.valid(entity)) {
        return entt::null;
    }
    Entity copy = entt::null;
    recorded([&] {
        const std::string text = savePrefabToString(world_, types_, entity);
        const Entity parent = parentOf(world_, entity);
        std::string error;
        if (!instantiatePrefabFromString(world_, types_, text, "duplicate", parent, &copy,
                                         &error)) {
            STOK_LOG_ERROR(Editor, "duplicate failed: {}", error);
            copy = entt::null;
            return false;
        }
        types_.setField(world_.registry(), copy, "Name", "value",
                        FieldValue{label(entity) + " (copy)"}, nullptr);
        selected_ = copy;
        return true;
    });
    if (copy != entt::null) {
        STOK_LOG_INFO(Editor, "duplicated {}", label(entity));
    }
    return copy;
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
        Command &last = history_.back();
        if (last.open && last.entity == id->guid && last.component == component &&
            last.field == field) {
            last.after = *after; // the same drag: one entry
            return true;
        }
    }
    Command command;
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
    selected_ = findById(selected);
}

bool SceneEditing::undo() {
    if (!canUndo()) {
        return false;
    }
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
    ++undone_;
    return true;
}

bool SceneEditing::redo() {
    if (!canRedo()) {
        return false;
    }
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
    ++redone_;
    return true;
}

void SceneEditing::endGesture() {
    if (!history_.empty()) {
        history_.back().open = false;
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
    selected_ = entt::null;
    clearHistory();
}

void SceneEditing::clearHistory() {
    history_.clear();
    cursor_ = 0;
}

void SceneEditing::publishStats(FrameStats &stats) const {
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
