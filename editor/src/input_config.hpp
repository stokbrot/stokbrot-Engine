#pragma once

#include "stok/platform/input_actions.hpp"

#include <nlohmann/json.hpp>

#include <string>
#include <vector>

namespace stok::editor {

// U6: the data side of the Input tab of Project Settings. The document is the JSON of config/input.json itself (schema: stok/platform/input_actions.hpp),
// edited in place so that fields the editor does not know survive. Nothing here draws; the checks run the engine's own parser.
//
//   InputJson doc = parseInputConfig(text, &error);
//   addInputAction(doc, 0, "Fire", ActionType::Button, &error);
//   addInputBinding(doc, 0, "Fire", inputBindingPresets(ActionType::Button)[0].binding);
//   validateInputConfig(doc, &error);   // before writing the file
using InputJson = nlohmann::json;

struct InputBindingPreset {
    std::string label;
    InputJson binding;
};

// The config a new project starts with (the same as templates/*/config/input.json).
const std::string &defaultInputConfigText();

// Parses and validates with ActionMap::parse; a null document and `error` set when the text is bad.
InputJson parseInputConfig(const std::string &text, std::string *error);
// True when the engine's ActionMap accepts the document; `error` names the problem.
bool validateInputConfig(const InputJson &doc, std::string *error);

// Context `context` (index) gets a new action. Refuses empty names, names with blanks, and names used anywhere in the document.
bool addInputAction(InputJson &doc, size_t context, const std::string &name, ActionType type, std::string *error);
bool removeInputAction(InputJson &doc, size_t context, size_t action);
bool addInputBinding(InputJson &doc, size_t context, size_t action, const InputJson &binding);
bool removeInputBinding(InputJson &doc, size_t context, size_t action, size_t binding);

// The "Add binding" menu of an action of that type: a few ready-made bindings (WASD, mouse delta, left stick, ...).
const std::vector<InputBindingPreset> &inputBindingPresets(ActionType type);
// "key Space", "keys W/S/A/D", "mouse delta x0.003", "gamepad South" - for the list.
std::string inputBindingSummary(const InputJson &binding);
ActionType inputActionType(const InputJson &action);
const char *inputActionTypeName(ActionType type);

} // namespace stok::editor
