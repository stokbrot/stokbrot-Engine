#include "input_config.hpp"

#include "stok/core/profile.hpp"

#include <algorithm>

namespace stok::editor {

namespace {

InputJson keys2D(const char *up, const char *down, const char *left, const char *right) {
    return {{"keys", {{"up", up}, {"down", down}, {"left", left}, {"right", right}}}};
}

} // namespace

const std::string &defaultInputConfigText() {
    static const std::string text = R"({
  "version": 1,
  "contexts": [
    {
      "name": "gameplay", "priority": 0, "blocking": false, "enabled": true,
      "actions": [
        { "name": "Move", "type": "axis2d",
          "bindings": [ { "keys": { "up": "W", "down": "S", "left": "A", "right": "D" } }, { "stick": "Left" } ] },
        { "name": "Look", "type": "axis2d", "clamp": false,
          "bindings": [ { "mouse": "delta", "scale": 0.003 }, { "stick": "Right", "scale": 2.0 } ] },
        { "name": "Jump", "type": "button", "bindings": [ { "key": "Space" }, { "gamepad": "South" } ] },
        { "name": "Run", "type": "button", "bindings": [ { "key": "LeftShift" } ] },
        { "name": "Crouch", "type": "button", "bindings": [ { "key": "LeftCtrl" } ] },
        { "name": "Interact", "type": "button", "bindings": [ { "key": "E" }, { "gamepad": "West" } ] },
        { "name": "Pause", "type": "button", "bindings": [ { "key": "Escape" } ] }
      ]
    }
  ]
}
)";
    return text;
}

InputJson parseInputConfig(const std::string &text, std::string *error) {
    STOK_PROFILE_ZONE("input config parse");
    InputJson doc = InputJson::parse(text, nullptr, false);
    if (doc.is_discarded() || !doc.is_object()) {
        if (error) {
            *error = "config/input.json is not valid JSON.";
        }
        return nullptr;
    }
    if (!validateInputConfig(doc, error)) {
        return nullptr;
    }
    return doc;
}

bool validateInputConfig(const InputJson &doc, std::string *error) {
    return ActionMap::parse(doc.dump(), "config/input.json", error).has_value();
}

bool addInputAction(InputJson &doc, size_t context, const std::string &name, ActionType type, std::string *error) {
    const auto fail = [&](const char *text) {
        if (error) {
            *error = text;
        }
        return false;
    };
    if (!doc.contains("contexts") || context >= doc["contexts"].size()) {
        return fail("There is no such context.");
    }
    if (name.empty() || name.find_first_of(" \t\"\\") != std::string::npos) {
        return fail("An action name has no blanks, quotes or backslashes, e.g. Fire or OpenMap.");
    }
    for (const InputJson &ctx : doc["contexts"]) {
        for (const InputJson &action : ctx.value("actions", InputJson::array())) {
            if (action.value("name", "") == name) {
                return fail("An action with that name exists already.");
            }
        }
    }
    InputJson &actions = doc["contexts"][context]["actions"];
    if (!actions.is_array()) {
        actions = InputJson::array();
    }
    actions.push_back({{"name", name}, {"type", inputActionTypeName(type)}, {"bindings", InputJson::array()}});
    return true;
}

namespace {

InputJson *actionAt(InputJson &doc, size_t context, size_t action) {
    if (!doc.contains("contexts") || context >= doc["contexts"].size()) {
        return nullptr;
    }
    InputJson &actions = doc["contexts"][context]["actions"];
    return actions.is_array() && action < actions.size() ? &actions[action] : nullptr;
}

} // namespace

bool removeInputAction(InputJson &doc, size_t context, size_t action) {
    if (!actionAt(doc, context, action)) {
        return false;
    }
    doc["contexts"][context]["actions"].erase(action);
    return true;
}

bool addInputBinding(InputJson &doc, size_t context, size_t action, const InputJson &binding) {
    InputJson *target = actionAt(doc, context, action);
    if (!target) {
        return false;
    }
    if (!(*target)["bindings"].is_array()) {
        (*target)["bindings"] = InputJson::array();
    }
    (*target)["bindings"].push_back(binding);
    return true;
}

bool removeInputBinding(InputJson &doc, size_t context, size_t action, size_t binding) {
    InputJson *target = actionAt(doc, context, action);
    if (!target || !(*target)["bindings"].is_array() || binding >= (*target)["bindings"].size()) {
        return false;
    }
    (*target)["bindings"].erase(binding);
    return true;
}

const std::vector<InputBindingPreset> &inputBindingPresets(ActionType type) {
    static const std::vector<InputBindingPreset> button = {
        {"Key...", {{"key", "Space"}}},
        {"Mouse button...", {{"mouse", "Left"}}},
        {"Gamepad South (A)", {{"gamepad", "South"}}},
        {"Gamepad East (B)", {{"gamepad", "East"}}},
        {"Gamepad West (X)", {{"gamepad", "West"}}},
        {"Gamepad North (Y)", {{"gamepad", "North"}}},
        {"Gamepad Start", {{"gamepad", "Start"}}},
        {"Left shoulder", {{"gamepad", "LeftShoulder"}}},
        {"Right shoulder", {{"gamepad", "RightShoulder"}}},
    };
    static const std::vector<InputBindingPreset> axis1d = {
        {"Two keys...", {{"keys", {{"negative", "Q"}, {"positive", "E"}}}}},
        {"Mouse wheel", {{"wheel", "y"}}},
        {"Left trigger", {{"trigger", "Left"}}},
        {"Right trigger", {{"trigger", "Right"}}},
    };
    static const std::vector<InputBindingPreset> axis2d = {
        {"WASD keys", keys2D("W", "S", "A", "D")},
        {"Arrow keys", keys2D("Up", "Down", "Left", "Right")},
        {"Mouse movement", {{"mouse", "delta"}, {"scale", 0.003}}},
        {"Left stick", {{"stick", "Left"}}},
        {"Right stick", {{"stick", "Right"}}},
    };
    switch (type) {
    case ActionType::Button: return button;
    case ActionType::Axis1D: return axis1d;
    case ActionType::Axis2D: return axis2d;
    }
    return button;
}

std::string inputBindingSummary(const InputJson &binding) {
    if (binding.contains("key")) {
        return "key " + binding["key"].get<std::string>();
    }
    if (binding.contains("keys")) {
        std::string text = "keys";
        for (const auto &[slot, key] : binding["keys"].items()) {
            text += " " + slot + "=" + key.get<std::string>();
        }
        return text;
    }
    std::string text;
    for (const char *field : {"mouse", "gamepad", "stick", "wheel", "trigger", "axis"}) {
        if (binding.contains(field) && binding[field].is_string()) {
            text = std::string(field) + " " + binding[field].get<std::string>();
            break;
        }
    }
    if (binding.contains("scale")) {
        text += " x" + std::to_string(binding["scale"].get<double>()).substr(0, 5);
    }
    return text.empty() ? "?" : text;
}

ActionType inputActionType(const InputJson &action) {
    const std::string type = action.value("type", "button");
    return type == "axis2d" ? ActionType::Axis2D : type == "axis1d" ? ActionType::Axis1D : ActionType::Button;
}

const char *inputActionTypeName(ActionType type) {
    return type == ActionType::Axis2D ? "axis2d" : type == ActionType::Axis1D ? "axis1d" : "button";
}

} // namespace stok::editor
