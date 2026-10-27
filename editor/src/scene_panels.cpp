#include "scene_panels.hpp"

#include "gizmo.hpp"
#include "stok/core/guid.hpp"
#include "stok/core/profile.hpp"

#include <glm/gtc/quaternion.hpp>
#include <imgui.h>

#include <algorithm>
#include <cstdio>
#include <cstring>

namespace stok::editor {

namespace {

constexpr const char *ENTITY_PAYLOAD = "stok.entity";

ImVec4 errorColor() {
    return ImVec4(1.0f, 0.45f, 0.4f, 1.0f);
}

} // namespace

void ScenePanels::drawHierarchy() {
    STOK_PROFILE_ZONE("hierarchy panel");
    if (ImGui::SmallButton("+ Entity")) {
        ImGui::OpenPopup("add_entity");
    }
    if (ImGui::BeginPopup("add_entity")) {
        drawAddEntityItems();
        ImGui::EndPopup();
    }
    ImGui::SameLine();
    ImGui::BeginDisabled(editing_.selected() == entt::null);
    if (ImGui::SmallButton("Delete")) {
        editing_.destroyEntity(editing_.selected());
    }
    ImGui::EndDisabled();
    ImGui::Separator();

    const std::vector<HierarchyRow> rows = editing_.rows();
    Entity toDestroy = entt::null, toCreateUnder = entt::null;
    std::pair<Entity, Entity> reparent{entt::null, entt::null};
    bool reparentWanted = false;
    for (const HierarchyRow &row : rows) {
        ImGui::PushID(static_cast<int>(entt::to_integral(row.entity)));
        ImGui::Indent(static_cast<float>(row.depth) * 14.0f);
        if (renaming_ == row.entity) {
            if (renameFocus_) {
                ImGui::SetKeyboardFocusHere();
                renameFocus_ = false;
            }
            const bool done = ImGui::InputText("##rename", renameText_, sizeof(renameText_),
                                               ImGuiInputTextFlags_EnterReturnsTrue |
                                                   ImGuiInputTextFlags_AutoSelectAll);
            if (done || (!ImGui::IsItemActive() && !renameFocus_ && ImGui::IsItemDeactivated())) {
                if (renameText_[0] != '\0' && editing_.label(row.entity) != renameText_) {
                    std::string renameError;
                    editing_.setField(row.entity, "Name", "value",
                                      FieldValue{std::string(renameText_)}, &renameError);
                    editing_.endGesture();
                }
                renaming_ = entt::null;
            } else if (ImGui::IsKeyPressed(ImGuiKey_Escape)) {
                renaming_ = entt::null;
            }
        } else if (ImGui::Selectable(row.label.c_str(), editing_.selected() == row.entity,
                                     ImGuiSelectableFlags_AllowDoubleClick)) {
            editing_.select(row.entity);
            if (ImGui::IsMouseDoubleClicked(0)) {
                beginRename(row.entity);
            }
        }
        ImGui::Unindent(static_cast<float>(row.depth) * 14.0f);
        if (ImGui::BeginDragDropSource()) {
            ImGui::SetDragDropPayload(ENTITY_PAYLOAD, &row.entity, sizeof(Entity));
            ImGui::TextUnformatted(row.label.c_str());
            ImGui::EndDragDropSource();
        }
        if (ImGui::BeginDragDropTarget()) {
            if (const ImGuiPayload *payload = ImGui::AcceptDragDropPayload(ENTITY_PAYLOAD)) {
                reparent = {*static_cast<const Entity *>(payload->Data), row.entity};
                reparentWanted = true;
            }
            ImGui::EndDragDropTarget();
        }
        if (ImGui::BeginPopupContextItem("row_menu")) {
            editing_.select(row.entity);
            if (ImGui::MenuItem("Create Child")) {
                toCreateUnder = row.entity;
            }
            if (ImGui::MenuItem("Rename", "F2")) {
                beginRename(row.entity);
            }
            if (ImGui::MenuItem("Duplicate", "Ctrl+D")) {
                editing_.duplicate(row.entity);
            }
            if (ImGui::MenuItem("Delete")) {
                toDestroy = row.entity;
            }
            ImGui::EndPopup();
        }
        ImGui::PopID();
    }
    if (rows.empty()) {
        ImGui::TextDisabled("The scene is empty.");
    }
    // dropping on the empty space below the rows makes the entity a root
    ImGui::InvisibleButton("##drop_root",
                           ImVec2(-1.0f, std::max(ImGui::GetContentRegionAvail().y, 8.0f)));
    if (ImGui::BeginDragDropTarget()) {
        if (const ImGuiPayload *payload = ImGui::AcceptDragDropPayload(ENTITY_PAYLOAD)) {
            reparent = {*static_cast<const Entity *>(payload->Data), entt::null};
            reparentWanted = true;
        }
        ImGui::EndDragDropTarget();
    }

    // changes after the rows were drawn: the list above must not change under the loop
    std::string error;
    if (reparentWanted && !editing_.reparent(reparent.first, reparent.second, &error)) {
        lastError_ = error;
    }
    if (toCreateUnder != entt::null) {
        editing_.select(editing_.createEntity("New Entity", toCreateUnder));
        beginRename(editing_.selected()); // a new entity is named right away
    }
    if (toDestroy != entt::null) {
        editing_.destroyEntity(toDestroy);
    }
    if (ImGui::IsWindowFocused() && renaming_ == entt::null && editing_.selected() != entt::null) {
        if (ImGui::IsKeyPressed(ImGuiKey_Delete, false)) {
            editing_.destroyEntity(editing_.selected());
        } else if (ImGui::IsKeyPressed(ImGuiKey_F2, false)) {
            beginRename(editing_.selected());
        }
    }
}

void ScenePanels::beginRename(Entity entity) {
    if (entity == entt::null) {
        return;
    }
    renaming_ = entity;
    renameFocus_ = true;
    std::snprintf(renameText_, sizeof(renameText_), "%s", editing_.label(entity).c_str());
}

// The shared items of the "+ Entity" list and the Entity menu.
void ScenePanels::drawAddEntityItems() {
    if (ImGui::MenuItem("Empty")) {
        editing_.select(editing_.createEntity("New Entity"));
        beginRename(editing_.selected());
    }
    for (const PrimitiveKind kind : ALL_PRIMITIVES) {
        if (ImGui::MenuItem(primitiveName(kind), nullptr, false,
                            static_cast<bool>(addPrimitive_))) {
            addPrimitive_(kind);
            beginRename(editing_.selected());
        }
    }
}

void ScenePanels::drawField(Entity entity, const ComponentInfo &component, const FieldInfo &field) {
    if (field.hidden) {
        return;
    }
    const std::optional<FieldValue> current = editing_.types().getField(
        editing_.world().registry(), entity, component.name, field.name, nullptr);
    if (!current) {
        return;
    }
    ++widgets_;
    ImGui::PushID(field.name.c_str());
    const ImGuiID widgetId = ImGui::GetID("v");
    ImGui::BeginDisabled(field.readOnly);
    ImGui::SetNextItemWidth(ImGui::GetContentRegionAvail().x * 0.62f);
    const char *label = field.displayName.c_str();
    const std::string widgetLabel = std::string("##") + field.name;

    std::optional<FieldValue> edited;
    const float min = field.min ? static_cast<float>(*field.min) : 0.0f,
                max = field.max ? static_cast<float>(*field.max) : 0.0f;
    const float speed = field.step > 0.0 ? static_cast<float>(field.step) : 0.01f;
    switch (field.type) {
    case FieldType::Bool: {
        bool value = std::get<bool>(*current);
        if (ImGui::Checkbox(widgetLabel.c_str(), &value)) {
            edited = value;
        }
        break;
    }
    case FieldType::Int: {
        int64_t value = std::get<int64_t>(*current);
        const int64_t low = field.min ? static_cast<int64_t>(*field.min) : INT64_MIN / 2,
                      high = field.max ? static_cast<int64_t>(*field.max) : INT64_MAX / 2;
        if (ImGui::DragScalar(widgetLabel.c_str(), ImGuiDataType_S64, &value, 1.0f, &low, &high)) {
            edited = value;
        }
        break;
    }
    case FieldType::Float: {
        float value = std::get<float>(*current);
        if (ImGui::DragFloat(widgetLabel.c_str(), &value, speed, min, max, "%.3f")) {
            edited = value;
        }
        break;
    }
    case FieldType::Vec3: {
        glm::vec3 value = std::get<glm::vec3>(*current);
        const bool changed = field.isColor
                                 ? ImGui::ColorEdit3(widgetLabel.c_str(), &value.x)
                                 : ImGui::DragFloat3(widgetLabel.c_str(), &value.x, speed);
        if (changed) {
            const bool isScale = component.name == "Transform" && field.name == "scale";
            edited = isScale && scaleLocked_
                         ? lockedUniformScale(std::get<glm::vec3>(*current), value)
                         : value;
        }
        break;
    }
    case FieldType::Quat: {
        // shown as Euler angles in degrees; while one is dragged the angles are kept as typed (the
        // round trip through the quaternion would jump)
        const glm::quat rotation = std::get<glm::quat>(*current);
        auto cached = eulerEdits_.find(widgetId);
        glm::vec3 degrees =
            cached != eulerEdits_.end() ? cached->second : glm::degrees(glm::eulerAngles(rotation));
        if (ImGui::DragFloat3(widgetLabel.c_str(), &degrees.x, 0.5f, 0.0f, 0.0f, "%.1f")) {
            eulerEdits_[widgetId] = degrees;
            edited = glm::normalize(glm::quat(glm::radians(degrees)));
        } else if (!ImGui::IsItemActive()) {
            eulerEdits_.erase(widgetId);
        }
        break;
    }
    case FieldType::Color: {
        glm::vec4 value = std::get<glm::vec4>(*current);
        // a read-only vec4 is numbers (MeshRenderer::lightmapScaleOffset, decision 107), not a
        // colour swatch
        const bool changed = field.readOnly ? ImGui::DragFloat4(widgetLabel.c_str(), &value.x,
                                                                speed, 0.0f, 0.0f, "%.3f")
                                            : ImGui::ColorEdit4(widgetLabel.c_str(), &value.x);
        if (changed) {
            edited = value;
        }
        break;
    }
    case FieldType::String: {
        char buffer[512];
        const std::string &text = std::get<std::string>(*current);
        std::snprintf(buffer, sizeof(buffer), "%s", text.c_str());
        if (ImGui::InputText(widgetLabel.c_str(), buffer, sizeof(buffer))) {
            edited = std::string(buffer);
        }
        break;
    }
    case FieldType::Guid: {
        // typed text is a GUID only when it parses: it is applied with Enter, and the box falls
        // back to the real value when left
        auto typed = textEdits_.find(widgetId);
        char buffer[64];
        std::snprintf(
            buffer, sizeof(buffer), "%s",
            (typed != textEdits_.end() ? typed->second : std::get<Guid>(*current).toString())
                .c_str());
        if (ImGui::InputText(widgetLabel.c_str(), buffer, sizeof(buffer),
                             ImGuiInputTextFlags_EnterReturnsTrue |
                                 ImGuiInputTextFlags_AutoSelectAll)) {
            if (const std::optional<Guid> parsed = Guid::parse(buffer)) {
                edited = *parsed;
                textEdits_.erase(widgetId);
            } else {
                lastError_ = "'" + std::string(buffer) + "' is not a GUID (32 hex digits)";
                textEdits_[widgetId] = buffer;
            }
        } else if (ImGui::IsItemActive()) {
            textEdits_[widgetId] = buffer;
        } else {
            textEdits_.erase(widgetId);
        }
        // an asset dragged from the Assets panel (Task 6.6)
        if (ImGui::BeginDragDropTarget()) {
            if (const ImGuiPayload *payload = ImGui::AcceptDragDropPayload("stok.asset")) {
                Guid dropped;
                std::memcpy(&dropped, payload->Data, sizeof(Guid));
                edited = dropped;
                textEdits_.erase(widgetId);
            }
            ImGui::EndDragDropTarget();
        }
        break;
    }
    case FieldType::EntityRef: {
        const Entity target = std::get<Entity>(*current);
        const std::string text = target != entt::null && editing_.world().valid(target)
                                     ? editing_.label(target)
                                     : "(none)";
        ImGui::TextDisabled("%s", text.c_str());
        break;
    }
    case FieldType::Enum: {
        int64_t index = std::get<int64_t>(*current);
        const bool known = index >= 0 && index < static_cast<int64_t>(field.enumNames.size());
        if (ImGui::BeginCombo(widgetLabel.c_str(),
                              known ? field.enumNames[static_cast<size_t>(index)].c_str() : "?")) {
            for (size_t i = 0; i < field.enumNames.size(); ++i) {
                if (ImGui::Selectable(field.enumNames[i].c_str(),
                                      static_cast<int64_t>(i) == index)) {
                    edited = static_cast<int64_t>(i);
                }
            }
            ImGui::EndCombo();
        }
        break;
    }
    case FieldType::Count_:
        break;
    }
    if (ImGui::IsItemDeactivated()) {
        editing_.endGesture(); // the drag or the typing is over: the next edit is a new undo step
    }
    ImGui::EndDisabled();
    if (!field.tooltip.empty()) {
        ImGui::SetItemTooltip("%s", field.tooltip.c_str());
    }
    ImGui::SameLine();
    ImGui::TextUnformatted(label);
    if (component.name == "Transform" &&
        field.name ==
            "scale") { // uniform scale: editing one number scales the other two by the same ratio
        ImGui::SameLine();
        ImGui::Checkbox("lock##scale_lock", &scaleLocked_);
        ImGui::SetItemTooltip(
            "Keep the proportions: changing one axis scales the other two by the same ratio");
    }
    if (edited) {
        std::string error;
        if (editing_.setField(entity, component.name, field.name, *edited, &error)) {
            lastError_.clear();
        } else {
            lastError_ = error;
        }
    }
    ImGui::PopID();
}

void ScenePanels::drawEditMenu() {
    // the shortcuts work from every panel, but not while text is being typed (the text field has
    // its own undo)
    const bool typing = ImGui::GetIO().WantTextInput;
    bool doUndo =
        !typing && ImGui::Shortcut(ImGuiMod_Ctrl | ImGuiKey_Z, ImGuiInputFlags_RouteGlobal);
    bool doRedo =
        !typing &&
        (ImGui::Shortcut(ImGuiMod_Ctrl | ImGuiKey_Y, ImGuiInputFlags_RouteGlobal) ||
         ImGui::Shortcut(ImGuiMod_Ctrl | ImGuiMod_Shift | ImGuiKey_Z, ImGuiInputFlags_RouteGlobal));
    if (ImGui::BeginMenu("Edit")) {
        doUndo |= ImGui::MenuItem("Undo", "Ctrl+Z", false, editing_.canUndo());
        doRedo |= ImGui::MenuItem("Redo", "Ctrl+Y", false, editing_.canRedo());
        ImGui::EndMenu();
    }
    const bool doDuplicate =
        !typing && editing_.selected() != entt::null &&
        ImGui::Shortcut(ImGuiMod_Ctrl | ImGuiKey_D, ImGuiInputFlags_RouteGlobal);
    if (ImGui::BeginMenu("Entity")) {
        if (ImGui::BeginMenu("Add")) {
            drawAddEntityItems();
            ImGui::EndMenu();
        }
        const bool has = editing_.selected() != entt::null;
        if (ImGui::MenuItem("Duplicate", "Ctrl+D", false, has)) {
            editing_.duplicate(editing_.selected());
        }
        if (ImGui::MenuItem("Rename", "F2", false, has)) {
            beginRename(editing_.selected());
        }
        if (ImGui::MenuItem("Delete", "Del", false, has)) {
            editing_.destroyEntity(editing_.selected());
        }
        ImGui::EndMenu();
    }
    if (doDuplicate) {
        editing_.duplicate(editing_.selected());
    }
    if (doUndo) {
        editing_.undo();
    } else if (doRedo) {
        editing_.redo();
    }
}

void ScenePanels::drawInspector() {
    STOK_PROFILE_ZONE("inspector panel");
    const Entity entity = editing_.selected();
    if (entity == entt::null) {
        ImGui::TextDisabled("Select an entity in the Hierarchy.");
        return;
    }
    ImGui::TextUnformatted(editing_.label(entity).c_str());
    ImGui::Separator();

    std::string removeComponent;
    for (const ComponentInfo *component : editing_.types().components()) {
        if (!component->has(editing_.world().registry(), entity)) {
            continue;
        }
        ImGui::PushID(component->name.c_str());
        const bool open =
            ImGui::CollapsingHeader(component->name.c_str(), ImGuiTreeNodeFlags_DefaultOpen);
        if (component->name != "Id" && ImGui::BeginPopupContextItem("component_menu")) {
            if (ImGui::MenuItem("Remove Component")) {
                removeComponent = component->name;
            }
            ImGui::EndPopup();
        }
        if (open) {
            if (component->isTag) {
                ImGui::TextDisabled("(no data)");
            }
            for (const FieldInfo &field : component->fields) {
                drawField(entity, *component, field);
            }
        }
        ImGui::PopID();
    }
    if (!removeComponent.empty()) {
        std::string error;
        if (!editing_.removeComponent(entity, removeComponent, &error)) {
            lastError_ = error;
        }
    }

    ImGui::Spacing();
    if (ImGui::Button("Add Component")) {
        ImGui::OpenPopup("add_component");
    }
    if (ImGui::BeginPopup("add_component")) {
        for (const ComponentInfo *component : editing_.types().components()) {
            if (component->name == "Id" || component->has(editing_.world().registry(), entity)) {
                continue;
            }
            if (ImGui::MenuItem(component->name.c_str())) {
                std::string error;
                if (!editing_.addComponent(entity, component->name, &error)) {
                    lastError_ = error;
                }
            }
        }
        ImGui::EndPopup();
    }
    if (!lastError_.empty()) {
        ImGui::PushStyleColor(ImGuiCol_Text, errorColor());
        ImGui::TextWrapped("%s", lastError_.c_str());
        ImGui::PopStyleColor();
    }
}

} // namespace stok::editor
