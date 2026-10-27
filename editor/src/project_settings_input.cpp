#include "project_settings.hpp"

#include "stok/core/log.hpp"
#include "stok/core/profile.hpp"

#include <imgui.h>

#include <filesystem>
#include <fstream>
#include <iterator>

STOK_DECLARE_LOG_CATEGORY(Editor)

namespace stok::editor {

namespace {

// ImGui key to the engine's key name (parseKey in stok/platform/input.hpp).
std::string keyNameOf(ImGuiKey key) {
    switch (key) {
    case ImGuiKey_UpArrow: return "Up";
    case ImGuiKey_DownArrow: return "Down";
    case ImGuiKey_LeftArrow: return "Left";
    case ImGuiKey_RightArrow: return "Right";
    default: break;
    }
    const char *name = ImGui::GetKeyName(key);
    return name ? name : "";
}

std::filesystem::path inputFile(const Project *project) {
    return project->rootDirectory() / "config" / "input.json";
}

} // namespace

void ProjectSettings::loadInput(Project *project) {
    const std::filesystem::path file = inputFile(project);
    std::string text;
    inputExists_ = std::filesystem::exists(file);
    if (inputExists_) {
        std::ifstream in(file, std::ios::binary);
        text.assign(std::istreambuf_iterator<char>(in), {});
    } else {
        text = defaultInputConfigText();
    }
    std::string error;
    input_ = parseInputConfig(text, &error);
    inputMessage_.clear();
    inputMessageIsError_ = false;
    if (input_.is_null()) {
        input_ = InputJson::object();
        inputMessage_ = "config/input.json cannot be used (" + error + "). Create default replaces it.";
        inputMessageIsError_ = true;
    }
    inputLoaded_ = true;
    inputDirty_ = !inputExists_;
    captureContext_ = captureAction_ = -1;
}

void ProjectSettings::drawInput(Project *project) {
    STOK_PROFILE_ZONE("project settings input");
    if (!inputLoaded_) {
        loadInput(project);
    }
    ImGui::TextDisabled("config/input.json: the actions game code asks for by name. Play and the player pick it up.");
    if (!inputExists_) {
        ImGui::TextColored(ImVec4(1.0f, 0.85f, 0.4f, 1.0f), "This project has no input file yet; Save creates it.");
    }
    if (ImGui::SmallButton("Create default")) {
        std::string error;
        input_ = parseInputConfig(defaultInputConfigText(), &error);
        inputDirty_ = true;
        inputMessage_ = "Default actions loaded; press Save input to write them.";
        inputMessageIsError_ = false;
    }
    ImGui::SameLine();
    if (ImGui::SmallButton("Reload from disk")) {
        inputLoaded_ = false;
    }

    // key capture: the next key press becomes the binding
    if (captureAction_ >= 0) {
        ImGui::TextColored(ImVec4(0.55f, 0.85f, 1.0f, 1.0f), "Press the key now (Esc cancels)...");
        for (int k = ImGuiKey_NamedKey_BEGIN; k < ImGuiKey_NamedKey_END; ++k) {
            const ImGuiKey key = static_cast<ImGuiKey>(k);
            if ((key >= ImGuiKey_MouseLeft && key <= ImGuiKey_MouseWheelY) || (key >= ImGuiKey_GamepadStart && key <= ImGuiKey_GamepadRStickDown)) {
                continue;
            }
            if (!ImGui::IsKeyPressed(key, false)) {
                continue;
            }
            if (key != ImGuiKey_Escape) {
                const std::string name = keyNameOf(key);
                const InputJson &action = input_["contexts"][captureContext_]["actions"][captureAction_];
                const InputJson binding = inputActionType(action) == ActionType::Axis1D
                                              ? InputJson{{"keys", {{"negative", name}, {"positive", name}}}}
                                              : InputJson{{"key", name}};
                addInputBinding(input_, static_cast<size_t>(captureContext_), static_cast<size_t>(captureAction_), binding);
                inputDirty_ = true;
            }
            captureContext_ = captureAction_ = -1;
            break;
        }
    }

    ImGui::BeginChild("##inputactions", ImVec2(0.0f, -ImGui::GetFrameHeightWithSpacing() * 3.0f), ImGuiChildFlags_Borders);
    int removeContext = -1;
    int removeAction = -1;
    if (input_.contains("contexts") && input_["contexts"].is_array()) {
        for (size_t c = 0; c < input_["contexts"].size(); ++c) {
            InputJson &ctx = input_["contexts"][c];
            ImGui::PushID(static_cast<int>(c));
            ImGui::SeparatorText(ctx.value("name", "context").c_str());
            if (ctx.contains("actions") && ctx["actions"].is_array()) {
                for (size_t a = 0; a < ctx["actions"].size(); ++a) {
                    InputJson &action = ctx["actions"][a];
                    const ActionType type = inputActionType(action);
                    ImGui::PushID(static_cast<int>(a));
                    const bool openNode = ImGui::TreeNodeEx("##action", ImGuiTreeNodeFlags_DefaultOpen | ImGuiTreeNodeFlags_SpanAvailWidth,
                                                            "%s  (%s)", action.value("name", "?").c_str(), inputActionTypeName(type));
                    if (openNode) {
                        int removeBinding = -1;
                        if (action.contains("bindings") && action["bindings"].is_array()) {
                            for (size_t b = 0; b < action["bindings"].size(); ++b) {
                                ImGui::PushID(static_cast<int>(b));
                                ImGui::BulletText("%s", inputBindingSummary(action["bindings"][b]).c_str());
                                ImGui::SameLine();
                                if (ImGui::SmallButton("x")) {
                                    removeBinding = static_cast<int>(b);
                                }
                                ImGui::PopID();
                            }
                        }
                        if (removeBinding >= 0) {
                            removeInputBinding(input_, c, a, static_cast<size_t>(removeBinding));
                            inputDirty_ = true;
                        }
                        if (type != ActionType::Axis2D) {
                            if (ImGui::SmallButton("+ Press a key")) {
                                captureContext_ = static_cast<int>(c);
                                captureAction_ = static_cast<int>(a);
                            }
                            ImGui::SameLine();
                        }
                        if (ImGui::SmallButton("+ Binding")) {
                            ImGui::OpenPopup("##addbinding");
                        }
                        ImGui::SameLine();
                        if (ImGui::SmallButton("Remove action")) {
                            removeContext = static_cast<int>(c);
                            removeAction = static_cast<int>(a);
                        }
                        if (ImGui::BeginPopup("##addbinding")) {
                            for (const InputBindingPreset &preset : inputBindingPresets(type)) {
                                if (ImGui::MenuItem(preset.label.c_str())) {
                                    addInputBinding(input_, c, a, preset.binding);
                                    inputDirty_ = true;
                                }
                            }
                            ImGui::EndPopup();
                        }
                        ImGui::TreePop();
                    }
                    ImGui::PopID();
                }
            }
            ImGui::PopID();
        }
    }
    if (removeAction >= 0) {
        removeInputAction(input_, static_cast<size_t>(removeContext), static_cast<size_t>(removeAction));
        inputDirty_ = true;
    }
    ImGui::EndChild();

    ImGui::SetNextItemWidth(160.0f);
    ImGui::InputTextWithHint("##newaction", "new action, e.g. Fire", newAction_, sizeof(newAction_));
    ImGui::SameLine();
    ImGui::SetNextItemWidth(90.0f);
    ImGui::Combo("##newactiontype", &newActionType_, "button\0axis1d\0axis2d\0");
    ImGui::SameLine();
    if (ImGui::SmallButton("Add action")) {
        std::string error;
        const ActionType type = newActionType_ == 0 ? ActionType::Button : newActionType_ == 1 ? ActionType::Axis1D : ActionType::Axis2D;
        if (!input_.contains("contexts") || !input_["contexts"].is_array() || input_["contexts"].empty()) {
            input_ = parseInputConfig(defaultInputConfigText(), &error);
        }
        if (addInputAction(input_, 0, newAction_, type, &error)) {
            newAction_[0] = '\0';
            inputDirty_ = true;
            inputMessage_.clear();
        } else {
            inputMessage_ = error;
            inputMessageIsError_ = true;
        }
    }

    ImGui::Separator();
    ImGui::BeginDisabled(!inputDirty_);
    if (ImGui::Button("Save input")) {
        std::string error;
        const std::filesystem::path file = inputFile(project);
        if (!validateInputConfig(input_, &error)) {
            inputMessage_ = error;
            inputMessageIsError_ = true;
            ++saveFailures_;
        } else {
            std::error_code ec;
            std::filesystem::create_directories(file.parent_path(), ec);
            std::ofstream out(file, std::ios::binary | std::ios::trunc);
            out << input_.dump(2) << "\n";
            out.close();
            if (out.fail()) {
                inputMessage_ = "Cannot write " + file.string();
                inputMessageIsError_ = true;
                ++saveFailures_;
            } else {
                inputMessage_ = "Saved config/input.json";
                inputMessageIsError_ = false;
                inputExists_ = true;
                inputDirty_ = false;
                ++inputSaves_;
                STOK_LOG_INFO(Editor, "input config saved to {}", file.string());
            }
        }
    }
    ImGui::EndDisabled();
    if (!inputMessage_.empty()) {
        ImGui::SameLine();
        ImGui::TextColored(inputMessageIsError_ ? ImVec4(1.0f, 0.5f, 0.45f, 1.0f) : ImVec4(0.55f, 0.85f, 0.55f, 1.0f), "%s",
                           inputMessage_.c_str());
    }
}

} // namespace stok::editor
