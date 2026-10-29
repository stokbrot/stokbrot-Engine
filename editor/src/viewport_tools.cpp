#include "viewport_tools.hpp"

#include "stok/core/frame_stats.hpp"
#include "stok/core/log.hpp"
#include "stok/core/profile.hpp"
#include "asset_browser.hpp"
#include "stok/scene/components.hpp"
#include "stok/scene/transform.hpp"

#include <imgui.h>
#include <imgui_internal.h>

#include <algorithm>
#include <cstring>
#include <utility>

STOK_DECLARE_LOG_CATEGORY(Editor)

namespace stok::editor {

namespace {

constexpr float CLICK_SLOP =
    4.0f; // pixels the pointer may move between press and release for it to still be a click

ImU32 axisColor(int axis, bool highlighted) {
    if (highlighted) {
        return IM_COL32(255, 220, 60, 255);
    }
    return axis == 0   ? IM_COL32(230, 70, 70, 255)
           : axis == 1 ? IM_COL32(90, 210, 90, 255)
                       : IM_COL32(80, 130, 240, 255);
}

} // namespace

void ViewportTools::setView(const glm::mat4 &viewProjection, const glm::vec3 &cameraPosition,
                            const glm::vec2 &targetSize) {
    view_.viewProjection = viewProjection;
    view_.cameraPosition = cameraPosition;
    view_.targetSize = targetSize;
    viewSet_ = true;
}

bool ViewportTools::currentTarget(GizmoTarget *out) const {
    const Entity entity = editing_.selected();
    if (entity == entt::null) {
        return false;
    }
    const entt::registry &registry = editing_.world().registry();
    const Transform *local = registry.try_get<Transform>(entity);
    const WorldTransform *world = registry.try_get<WorldTransform>(entity);
    if (!local || !world || !world->computed) {
        return false;
    }
    const Transform decomposed = fromMatrix(world->world);
    out->position = glm::vec3(world->world[3]);
    out->rotation = glm::normalize(decomposed.rotation);
    out->scale = local->scale;
    return true;
}

void ViewportTools::apply(const GizmoTarget &moved) {
    const Entity entity = editing_.selected();
    const World &world = editing_.world();
    glm::mat4 parentWorld(1.0f);
    if (const Entity parent = parentOf(world, entity); parent != entt::null) {
        if (const WorldTransform *wt = world.registry().try_get<WorldTransform>(parent)) {
            parentWorld = wt->world;
        }
    }
    std::string error;
    // The primary entity gets the gizmo's pose; the other selected ones get the same change in local
    // space (a position offset, a rotation delta, a scale ratio), all in one undo step.
    const Transform *oldLocal = world.registry().try_get<Transform>(entity);
    if (!oldLocal) {
        return;
    }
    const Transform before = *oldLocal;
    const std::vector<Entity> all = editing_.selection();
    editing_.beginEditGroup();
    switch (gizmo_.mode) {
    case GizmoMode::Translate: {
        const glm::vec3 position =
            glm::vec3(glm::inverse(parentWorld) * glm::vec4(moved.position, 1.0f));
        const glm::vec3 delta = position - before.position;
        editing_.setField(entity, "Transform", "position", position, &error);
        for (const Entity other : all) {
            if (const Transform *t = world.registry().try_get<Transform>(other);
                other != entity && t) {
                editing_.setField(other, "Transform", "position", t->position + delta, &error);
            }
        }
        break;
    }
    case GizmoMode::Rotate: {
        const glm::quat rotation = glm::normalize(
            glm::inverse(glm::normalize(fromMatrix(parentWorld).rotation)) * moved.rotation);
        const glm::quat delta = rotation * glm::inverse(before.rotation);
        editing_.setField(entity, "Transform", "rotation", rotation, &error);
        for (const Entity other : all) {
            if (const Transform *t = world.registry().try_get<Transform>(other);
                other != entity && t) {
                editing_.setField(other, "Transform", "rotation", glm::normalize(delta * t->rotation),
                                  &error);
            }
        }
        break;
    }
    case GizmoMode::Scale: {
        editing_.setField(entity, "Transform", "scale", moved.scale, &error);
        for (const Entity other : all) {
            if (const Transform *t = world.registry().try_get<Transform>(other);
                other != entity && t) {
                glm::vec3 scale = t->scale;
                for (int axis = 0; axis < 3; ++axis) {
                    if (std::abs(before.scale[axis]) > 1e-6f) {
                        scale[axis] *= moved.scale[axis] / before.scale[axis];
                    }
                }
                editing_.setField(other, "Transform", "scale", scale, &error);
            }
        }
        break;
    }
    }
    editing_.endEditGroup();
}

void ViewportTools::draw() {
    STOK_PROFILE_ZONE("viewport tools");
    ImGuiIO &io = ImGui::GetIO();
    const bool windowHovered = ImGui::IsWindowHovered();

    // the toolbar
    bool toolbarHovered = false;
    const ImVec2 origin = ImGui::GetCursorScreenPos(); // the panel has no padding: this is the
                                                       // picture's top left corner
    ImGui::SetCursorScreenPos(ImVec2(origin.x + 8.0f, origin.y + 8.0f));
    const struct {
        const char *label;
        GizmoMode mode;
    } modes[] = {{"Move (W)", GizmoMode::Translate},
                 {"Rotate (E)", GizmoMode::Rotate},
                 {"Scale (R)", GizmoMode::Scale}};
    if (scenes_.sceneName) {
        ImGui::SetNextItemWidth(190.0f);
        if (ImGui::BeginCombo("##scene", scenes_.sceneName().c_str())) {
            for (const std::string &file : scenes_.listScenes()) {
                if (ImGui::Selectable(file.c_str())) {
                    scenes_.openScene(file);
                }
                if (ImGui::BeginPopupContextItem("scene_menu")) {
                    if (scenes_.renameScene && ImGui::MenuItem("Rename...")) {
                        scenes_.renameScene(file);
                    }
                    if (scenes_.deleteScene && ImGui::MenuItem("Delete...")) {
                        scenes_.deleteScene(file);
                    }
                    ImGui::EndPopup();
                }
            }
            ImGui::EndCombo();
        }
        toolbarHovered |= ImGui::IsItemHovered() || ImGui::IsPopupOpen("##scene");
        ImGui::SameLine();
    }
    for (const auto &entry : modes) {
        const bool active = gizmo_.mode == entry.mode;
        if (active) {
            ImGui::PushStyleColor(ImGuiCol_Button, ImGui::GetStyleColorVec4(ImGuiCol_ButtonActive));
        }
        if (ImGui::SmallButton(entry.label) && !gizmo_.dragging()) {
            gizmo_.mode = entry.mode;
        }
        if (active) {
            ImGui::PopStyleColor();
        }
        toolbarHovered |= ImGui::IsItemHovered();
        ImGui::SameLine();
    }
    if (play_.state) {
        const int state = play_.state();
        ImGui::TextDisabled("|");
        ImGui::SameLine();
        if (ImGui::SmallButton(state == 1 ? "Pause" : state == 2 ? "Resume" : "Play")) {
            state == 1 ? play_.pause() : play_.play();
        }
        toolbarHovered |= ImGui::IsItemHovered();
        ImGui::SameLine();
        ImGui::BeginDisabled(state == 0);
        if (ImGui::SmallButton("Stop")) {
            play_.stop();
        }
        ImGui::EndDisabled();
        toolbarHovered |= ImGui::IsItemHovered();
        ImGui::SameLine();
        if (scenes_.playInPlayer) {
            const bool running = scenes_.playerRunning && scenes_.playerRunning();
            ImGui::BeginDisabled(state != 0 || running);
            if (ImGui::SmallButton(running ? "Standalone running" : "Play Standalone")) {
                scenes_.playInPlayer();
            }
            ImGui::EndDisabled();
            toolbarHovered |= ImGui::IsItemHovered();
            ImGui::SameLine();
            if (running && scenes_.stopPlayer) {
                if (ImGui::SmallButton("Stop Standalone")) {
                    scenes_.stopPlayer();
                }
                toolbarHovered |= ImGui::IsItemHovered();
                ImGui::SameLine();
            }
        }
        if (haveSnapCVars_) {
            const bool on = snapCVars_.enabled.get();
            if (on) {
                ImGui::PushStyleColor(ImGuiCol_Button, ImGui::GetStyleColorVec4(ImGuiCol_ButtonActive));
            }
            if (ImGui::SmallButton("Snap")) {
                snapCVars_.enabled.set(!on);
            }
            if (on) {
                ImGui::PopStyleColor();
            }
            if (ImGui::IsItemHovered()) {
                ImGui::SetTooltip("Snap to a grid while dragging a handle (Ctrl while dragging flips it)");
            }
            toolbarHovered |= ImGui::IsItemHovered();
            ImGui::SameLine();
            if (ImGui::SmallButton("v##snapvalues")) {
                ImGui::OpenPopup("##snappopup");
            }
            toolbarHovered |= ImGui::IsItemHovered() || ImGui::IsPopupOpen("##snappopup");
            if (ImGui::BeginPopup("##snappopup")) {
                float move = static_cast<float>(snapCVars_.move.get());
                float rotate = static_cast<float>(snapCVars_.rotateDegrees.get());
                float scale = static_cast<float>(snapCVars_.scale.get());
                ImGui::SetNextItemWidth(90.0f);
                if (ImGui::DragFloat("Move (m)", &move, 0.05f, 0.01f, 100.0f, "%.2f")) {
                    snapCVars_.move.set(std::max(0.01, static_cast<double>(move)));
                }
                ImGui::SetNextItemWidth(90.0f);
                if (ImGui::DragFloat("Rotate (deg)", &rotate, 0.5f, 0.1f, 180.0f, "%.1f")) {
                    snapCVars_.rotateDegrees.set(std::max(0.1, static_cast<double>(rotate)));
                }
                ImGui::SetNextItemWidth(90.0f);
                if (ImGui::DragFloat("Scale", &scale, 0.01f, 0.01f, 10.0f, "%.2f")) {
                    snapCVars_.scale.set(std::max(0.01, static_cast<double>(scale)));
                }
                ImGui::EndPopup();
            }
            ImGui::SameLine();
        }
        if (state != 0) {
            ImGui::TextColored(ImVec4(1.0f, 0.75f, 0.3f, 1.0f), state == 1 ? "PLAYING" : "PAUSED");
            ImGui::SameLine();
        }
    }
    ImGui::NewLine();

    // while Play runs the picture belongs to the game: no gizmo, no picking, no editing shortcuts
    // (RMB held there drives the game's look)
    const bool playing = play_.state && play_.state() != 0;
    const bool flying = playing || io.MouseDown[1] || io.MouseDown[2] || io.KeyAlt;
    if (windowHovered && !flying && !io.WantTextInput && !gizmo_.dragging()) {
        if (ImGui::IsKeyPressed(ImGuiKey_W, false)) {
            gizmo_.mode = GizmoMode::Translate;
        } else if (ImGui::IsKeyPressed(ImGuiKey_E, false)) {
            gizmo_.mode = GizmoMode::Rotate;
        } else if (ImGui::IsKeyPressed(ImGuiKey_R, false)) {
            gizmo_.mode = GizmoMode::Scale;
        }
    }

    GizmoTarget target;
    const bool haveTarget = viewSet_ && !playing && currentTarget(&target);
    if (windowHovered && !flying && !io.WantTextInput && !gizmo_.dragging()) {
        if (haveTarget && ImGui::IsKeyPressed(ImGuiKey_F, false)) { // look at the selected entity
            focusRequest_ = FocusRequest{
                target.position,
                3.0f + 2.0f * std::max({target.scale.x, target.scale.y, target.scale.z})};
        } else if (editing_.selected() != entt::null &&
                   ImGui::IsKeyPressed(ImGuiKey_Delete, false)) { // as in the Hierarchy
            editing_.destroySelection();
            return;
        }
    }
    const glm::vec2 mouse(io.MousePos.x, io.MousePos.y);

    // the drag in progress
    if (gizmo_.dragging()) {
        if (haveSnapCVars_) { // the magnet, flipped while Ctrl is held
            gizmo_.snap.active = snapCVars_.enabled.get() != io.KeyCtrl;
            gizmo_.snap.move = static_cast<float>(snapCVars_.move.get());
            gizmo_.snap.rotate = glm::radians(static_cast<float>(snapCVars_.rotateDegrees.get()));
            gizmo_.snap.scale = static_cast<float>(snapCVars_.scale.get());
        }
        if (io.MouseDown[0] && haveTarget) {
            if (const std::optional<GizmoTarget> moved = gizmo_.drag(view_, mouse)) {
                apply(*moved);
            }
        } else {
            gizmo_.end();
            editing_.endGesture();
        }
    }

    hoveredAxis_ = -1;
    if (haveTarget && !gizmo_.dragging() && windowHovered && !toolbarHovered && !flying) {
        hoveredAxis_ = gizmo_.hover(view_, target, mouse);
    }

    // a press: grabs a handle, or may turn out to be a click on the picture
    if (windowHovered && !toolbarHovered && !flying &&
        ImGui::IsMouseClicked(ImGuiMouseButton_Left)) {
        if (hoveredAxis_ >= 0 && gizmo_.begin(view_, target, mouse)) {
            ++drags_;
        } else {
            pendingClick_ = mouse;
            pickMode_ = io.KeyCtrl ? PickMode::Toggle : (io.KeyShift ? PickMode::Add : PickMode::Replace);
        }
    }
    if (pendingClick_ && ImGui::IsMouseReleased(ImGuiMouseButton_Left)) {
        if (glm::length(mouse - *pendingClick_) <= CLICK_SLOP && windowHovered && !io.KeyAlt) {
            pickRequest_ = glm::ivec2(static_cast<int>(mouse.x), static_cast<int>(mouse.y));
            ++pickRequests_;
        }
        pendingClick_.reset();
    }

    // a material tile dropped on the picture: pick what is under the cursor, assignMaterial() does the rest (pickResolved)
    if (isMaterial_ && !playing && ImGui::GetDragDropPayload() != nullptr && ImGui::GetDragDropPayload()->IsDataType(AssetBrowser::PAYLOAD)) {
        const ImRect area = ImGui::GetCurrentWindow()->InnerRect;
        if (ImGui::BeginDragDropTargetCustom(area, ImGui::GetID("material_drop"))) {
            if (const ImGuiPayload *payload = ImGui::AcceptDragDropPayload(AssetBrowser::PAYLOAD); payload != nullptr && payload->DataSize == sizeof(Guid)) {
                Guid dropped;
                std::memcpy(&dropped, payload->Data, sizeof(Guid));
                if (isMaterial_(dropped)) {
                    dropMaterial_ = dropped;
                    pickRequest_ = glm::ivec2(static_cast<int>(io.MousePos.x), static_cast<int>(io.MousePos.y));
                    ++pickRequests_;
                    ++materialDrops_;
                }
            }
            ImGui::EndDragDropTarget();
        }
    }

    // the handles
    if (haveTarget) {
        ImDrawList *list = ImGui::GetWindowDrawList();
        for (int axis = 0; axis < 3; ++axis) {
            const bool highlighted =
                gizmo_.dragging() ? gizmo_.activeAxis() == axis : hoveredAxis_ == axis;
            if (gizmo_.dragging() && !highlighted) {
                continue; // while one is dragged the others get out of the way
            }
            const ImU32 color = axisColor(axis, highlighted);
            std::vector<ImVec2> points;
            for (const glm::vec3 &point : gizmo_.handle(view_, target, axis)) {
                if (const std::optional<glm::vec2> pixel = projectToPixel(view_, point)) {
                    points.emplace_back(pixel->x, pixel->y);
                }
            }
            if (points.size() < 2) {
                continue;
            }
            list->AddPolyline(points.data(), static_cast<int>(points.size()), color,
                              ImDrawFlags_None, highlighted ? 3.5f : 2.5f);
            if (gizmo_.mode == GizmoMode::Translate) {
                list->AddCircleFilled(points.back(), 5.0f, color);
            } else if (gizmo_.mode == GizmoMode::Scale) {
                list->AddRectFilled(ImVec2(points.back().x - 4.0f, points.back().y - 4.0f),
                                    ImVec2(points.back().x + 4.0f, points.back().y + 4.0f), color);
            }
        }
        if (gizmo_.mode == GizmoMode::Scale) { // the centre box: all three axes together (drag
                                               // right or up to grow, left or down to shrink)
            if (const std::optional<glm::vec2> center = projectToPixel(view_, target.position)) {
                const bool highlighted = gizmo_.dragging()
                                             ? gizmo_.activeAxis() == Gizmo::UNIFORM_HANDLE
                                             : hoveredAxis_ == Gizmo::UNIFORM_HANDLE;
                const float half = gizmo_.centerHalfSize * (highlighted ? 1.0f : 0.8f);
                list->AddRectFilled(ImVec2(center->x - half, center->y - half),
                                    ImVec2(center->x + half, center->y + half),
                                    highlighted ? IM_COL32(255, 255, 255, 255)
                                                : IM_COL32(200, 200, 200, 220));
            }
        }
    }
}

std::optional<glm::ivec2> ViewportTools::takePickRequest() {
    const std::optional<glm::ivec2> request = pickRequest_;
    pickRequest_.reset();
    return request;
}

std::optional<ViewportTools::FocusRequest> ViewportTools::takeFocusRequest() {
    const std::optional<FocusRequest> request = focusRequest_;
    focusRequest_.reset();
    return request;
}

bool ViewportTools::assignMaterial(Entity entity, Guid material, std::string *error) {
    if (entity == entt::null) {
        if (error != nullptr) {
            *error = "No entity under the cursor.";
        }
        return false;
    }
    if (!editing_.setField(entity, "MeshRenderer", "material", material, error)) {
        return false;
    }
    editing_.select(entity);
    ++materialAssigned_;
    return true;
}

void ViewportTools::pickResolved(Entity entity) {
    if (dropMaterial_) {
        const Guid material = *std::exchange(dropMaterial_, std::nullopt);
        std::string error;
        if (!assignMaterial(entity, material, &error)) {
            STOK_LOG_WARN(Editor, "material drop: {}", error);
        }
        return;
    }
    if (entity != entt::null) {
        ++pickHits_;
    }
    if (pickMode_ == PickMode::Replace) {
        editing_.select(entity);
    } else if (entity != entt::null) { // Ctrl / Shift on empty space keeps the selection
        pickMode_ == PickMode::Toggle ? editing_.toggleSelect(entity)
                                      : editing_.addToSelection(entity);
    }
    pickMode_ = PickMode::Replace;
}

void ViewportTools::publishStats(FrameStats &stats) const {
    stats.setCounter("editor.gizmo.drags", drags_);
    stats.setCounter("editor.pick.requests", pickRequests_);
    stats.setCounter("editor.pick.hits", pickHits_);
    stats.setCounter("editor.material.drops", materialDrops_);
    stats.setCounter("editor.material.assigned", materialAssigned_);
    const Entity selected = editing_.selected();
    stats.setCounter("editor.selection",
                     selected == entt::null
                         ? 0
                         : static_cast<int64_t>(entt::entt_traits<Entity>::to_entity(selected)) +
                               1);
}

} // namespace stok::editor
