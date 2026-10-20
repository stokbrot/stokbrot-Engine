#include "stok/platform/input_script.hpp"

#include "stok/core/profile.hpp"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <fstream>
#include <sstream>

namespace stok {

namespace {

using nlohmann::json;

constexpr const char *EVENT_TYPES = "key_down, key_up, mouse_down, mouse_up, mouse_move, mouse_wheel, gamepad_connected, "
                                    "gamepad_disconnected, gamepad_axis, gamepad_down, gamepad_up, focus_lost";

// Reads fields of one event object; the first problem found is kept in `problem`.
class EventReader {
  public:
    explicit EventReader(const json &object) : object_(object) {}
    const std::string &problem() const { return problem_; }
    bool ok() const { return problem_.empty(); }

    bool has(const char *name) const { return object_.contains(name); }

    int64_t integer(const char *name, bool required, int64_t fallback, int64_t low, int64_t high) {
        if (!has(name)) {
            if (required) {
                fail(std::string("missing field \"") + name + "\"");
            }
            return fallback;
        }
        const json &value = object_[name];
        if (!value.is_number_integer()) {
            fail(std::string("field \"") + name + "\" must be an integer");
            return fallback;
        }
        const int64_t v = value.get<int64_t>();
        if (v < low || v > high) {
            fail(std::string("field \"") + name + "\" must be between " + std::to_string(low) + " and " + std::to_string(high) +
                 ", got " + std::to_string(v));
            return fallback;
        }
        return v;
    }

    float number(const char *name, bool required, float fallback) {
        if (!has(name)) {
            if (required) {
                fail(std::string("missing field \"") + name + "\"");
            }
            return fallback;
        }
        if (!object_[name].is_number()) {
            fail(std::string("field \"") + name + "\" must be a number");
            return fallback;
        }
        return object_[name].get<float>();
    }

    std::string text(const char *name) {
        if (!has(name)) {
            fail(std::string("missing field \"") + name + "\"");
            return {};
        }
        if (!object_[name].is_string()) {
            fail(std::string("field \"") + name + "\" must be a string");
            return {};
        }
        return object_[name].get<std::string>();
    }

    void fail(const std::string &message) {
        if (problem_.empty()) {
            problem_ = message;
        }
    }

  private:
    const json &object_;
    std::string problem_;
};

// Fills `out` from one event object, or returns the reason it is invalid.
std::string readEvent(const json &object, ScriptedEvent &out) {
    if (!object.is_object()) {
        return "must be an object";
    }
    EventReader reader(object);
    out.frame = reader.integer("frame", true, 0, 0, 1'000'000'000'000LL);
    const std::string type = reader.text("type");
    if (!reader.ok()) {
        return reader.problem();
    }
    InputEvent &event = out.event;

    auto readKey = [&] {
        const std::string name = reader.text("key");
        if (reader.ok() && !parseKey(name, event.key)) {
            reader.fail("unknown key \"" + name + "\" (names like W, Space, LeftShift, F5, Keypad0)");
        }
    };
    auto readMouseButton = [&] {
        const std::string name = reader.text("button");
        if (reader.ok() && !parseMouseButton(name, event.mouseButton)) {
            reader.fail("unknown mouse button \"" + name + "\" (Left, Middle, Right, X1, X2)");
        }
    };
    auto readPad = [&] { event.gamepad = static_cast<int>(reader.integer("pad", false, 0, 0, MAX_GAMEPADS - 1)); };

    if (type == "key_down" || type == "key_up") {
        event.type = type == "key_down" ? InputEventType::KeyDown : InputEventType::KeyUp;
        readKey();
    } else if (type == "mouse_down" || type == "mouse_up") {
        event.type = type == "mouse_down" ? InputEventType::MouseButtonDown : InputEventType::MouseButtonUp;
        readMouseButton();
    } else if (type == "mouse_move") {
        event.type = InputEventType::MouseMove;
        event.dx = reader.number("dx", false, 0.0f);
        event.dy = reader.number("dy", false, 0.0f);
        if (reader.has("x") != reader.has("y")) {
            reader.fail("\"x\" and \"y\" (the pointer position) must be given together");
        } else if (reader.has("x")) {
            event.hasPosition = true;
            event.x = reader.number("x", true, 0.0f);
            event.y = reader.number("y", true, 0.0f);
        }
    } else if (type == "mouse_wheel") {
        event.type = InputEventType::MouseWheel;
        event.dx = reader.number("dx", false, 0.0f);
        event.dy = reader.number("dy", false, 0.0f);
    } else if (type == "gamepad_connected" || type == "gamepad_disconnected") {
        event.type = type == "gamepad_connected" ? InputEventType::GamepadConnected : InputEventType::GamepadDisconnected;
        readPad();
    } else if (type == "gamepad_axis") {
        event.type = InputEventType::GamepadAxis;
        readPad();
        const std::string name = reader.text("axis");
        if (reader.ok() && !parseGamepadAxis(name, event.gamepadAxis)) {
            reader.fail("unknown gamepad axis \"" + name + "\" (LeftX, LeftY, RightX, RightY, LeftTrigger, RightTrigger)");
        }
        event.value = reader.number("value", true, 0.0f);
        if (reader.ok()) {
            const bool trigger = event.gamepadAxis == GamepadAxis::LeftTrigger || event.gamepadAxis == GamepadAxis::RightTrigger;
            if (event.value < (trigger ? 0.0f : -1.0f) || event.value > 1.0f) {
                reader.fail(std::string("\"value\" of a ") + (trigger ? "trigger must be between 0 and 1" : "stick axis must be between -1 and 1"));
            }
        }
    } else if (type == "gamepad_down" || type == "gamepad_up") {
        event.type = type == "gamepad_down" ? InputEventType::GamepadButtonDown : InputEventType::GamepadButtonUp;
        readPad();
        const std::string name = reader.text("button");
        if (reader.ok() && !parseGamepadButton(name, event.gamepadButton)) {
            reader.fail("unknown gamepad button \"" + name + "\" (South, East, West, North, Back, Start, LeftShoulder, DpadUp, ...)");
        }
    } else if (type == "focus_lost") {
        event.type = InputEventType::FocusLost;
    } else {
        reader.fail("unknown type \"" + type + "\" (known: " + EVENT_TYPES + ")");
    }
    return reader.problem();
}

} // namespace

std::optional<InputScript> InputScript::load(const std::filesystem::path &path, std::string *error) {
    STOK_PROFILE_ZONE("InputScript::load");
    std::ifstream file(path, std::ios::binary);
    if (!file) {
        if (error) {
            *error = path.string() + ": cannot open input script";
        }
        return std::nullopt;
    }
    std::stringstream content;
    content << file.rdbuf();
    return parse(content.str(), path.string(), error);
}

std::optional<InputScript> InputScript::parse(std::string_view text, std::string_view sourceName, std::string *error) {
    auto fail = [&](const std::string &message) -> std::optional<InputScript> {
        if (error) {
            *error = std::string(sourceName) + ": " + message;
        }
        return std::nullopt;
    };

    json document;
    try {
        document = json::parse(text);
    } catch (const json::parse_error &e) {
        return fail(std::string("invalid JSON: ") + e.what());
    }
    if (!document.is_object() || !document.contains("events") || !document["events"].is_array()) {
        return fail("expected an object with an \"events\" array");
    }
    if (document.contains("version") && !(document["version"].is_number_integer() && document["version"].get<int>() == 1)) {
        return fail("unsupported script \"version\" (this engine reads version 1)");
    }

    InputScript script;
    const json &events = document["events"];
    script.events_.reserve(events.size());
    for (size_t i = 0; i < events.size(); ++i) {
        ScriptedEvent scripted;
        if (const std::string problem = readEvent(events[i], scripted); !problem.empty()) {
            return fail("events[" + std::to_string(i) + "]: " + problem);
        }
        script.events_.push_back(scripted);
    }
    // frames in order; events of one frame keep the order of the file
    std::stable_sort(script.events_.begin(), script.events_.end(),
                     [](const ScriptedEvent &a, const ScriptedEvent &b) { return a.frame < b.frame; });
    return script;
}

std::span<const ScriptedEvent> InputScript::eventsFor(int64_t frame) const {
    const auto range = std::equal_range(events_.begin(), events_.end(), ScriptedEvent{frame, {}},
                                        [](const ScriptedEvent &a, const ScriptedEvent &b) { return a.frame < b.frame; });
    // built from the data pointer, never by dereferencing an end() iterator when nothing matches
    return {events_.data() + (range.first - events_.begin()), static_cast<size_t>(range.second - range.first)};
}

} // namespace stok
