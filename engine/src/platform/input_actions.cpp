#include "stok/platform/input_actions.hpp"

#include "stok/core/log.hpp"
#include "stok/core/profile.hpp"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <cctype>
#include <cmath>
#include <fstream>
#include <sstream>

namespace stok {

STOK_DEFINE_LOG_CATEGORY(InputActions, "input.actions")

const char *actionTypeName(ActionType type) {
    switch (type) {
    case ActionType::Button: return "button";
    case ActionType::Axis1D: return "axis1d";
    case ActionType::Axis2D: return "axis2d";
    }
    return "?";
}

namespace {

using nlohmann::json;

struct ParseError {
    std::string message;
};

std::string lower(std::string_view text) {
    std::string out(text);
    std::transform(out.begin(), out.end(), out.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return out;
}

// Reads fields of one JSON object; every problem is thrown as a ParseError with `where` in front.
class Reader {
  public:
    Reader(const json &object, std::string where) : object_(object), where_(std::move(where)) {
        if (!object.is_object()) {
            fail("must be an object");
        }
    }
    [[noreturn]] void fail(const std::string &message) const { throw ParseError{where_ + ": " + message}; }
    bool has(const char *name) const { return object_.contains(name); }
    const json &at(const char *name) const { return object_.at(name); }

    std::string text(const char *name) const {
        if (!has(name)) {
            fail(std::string("missing field \"") + name + "\"");
        }
        if (!at(name).is_string()) {
            fail(std::string("field \"") + name + "\" must be a string");
        }
        return at(name).get<std::string>();
    }
    bool boolean(const char *name, bool fallback) const {
        if (!has(name)) {
            return fallback;
        }
        if (!at(name).is_boolean()) {
            fail(std::string("field \"") + name + "\" must be true or false");
        }
        return at(name).get<bool>();
    }
    float number(const char *name, float fallback) const {
        if (!has(name)) {
            return fallback;
        }
        if (!at(name).is_number()) {
            fail(std::string("field \"") + name + "\" must be a number");
        }
        return at(name).get<float>();
    }
    int integer(const char *name, int fallback) const {
        if (!has(name)) {
            return fallback;
        }
        if (!at(name).is_number_integer()) {
            fail(std::string("field \"") + name + "\" must be an integer");
        }
        return at(name).get<int>();
    }
    const std::string &where() const { return where_; }

  private:
    const json &object_;
    std::string where_;
};

Key keyField(const Reader &r, const std::string &name) {
    Key key{};
    if (!parseKey(name, key)) {
        r.fail("unknown key \"" + name + "\"");
    }
    return key;
}

ActionBinding parseBinding(const json &node, ActionType type, const std::string &where) {
    Reader r(node, where);
    ActionBinding b;
    b.scale = r.number("scale", 1.0f);
    b.invertY = r.boolean("invert_y", false);
    if (!std::isfinite(b.scale)) {
        r.fail("\"scale\" must be finite");
    }
    if (b.invertY && type != ActionType::Axis2D) {
        r.fail("\"invert_y\" only belongs on axis2d actions");
    }
    if (type == ActionType::Button && (r.has("scale") || r.has("invert_y"))) {
        r.fail("a button binding has no \"scale\" or \"invert_y\"");
    }

    auto badForType = [&](const char *form) { r.fail(std::string("the form \"") + form + "\" is not valid for " + actionTypeName(type) + " actions"); };

    if (r.has("key")) {
        if (type != ActionType::Button) {
            badForType("key");
        }
        b.kind = ActionBinding::Kind::Key;
        b.key = keyField(r, r.text("key"));
    } else if (r.has("mouse")) {
        const std::string name = r.text("mouse");
        if (type == ActionType::Button) {
            b.kind = ActionBinding::Kind::MouseButton;
            if (!parseMouseButton(name, b.mouseButton)) {
                r.fail("unknown mouse button \"" + name + "\"");
            }
        } else {
            b.kind = ActionBinding::Kind::MouseMotion;
            const std::string n = lower(name);
            if (type == ActionType::Axis1D && (n == "x" || n == "y")) {
                b.component = n == "x" ? 0 : 1;
            } else if (type == ActionType::Axis2D && n == "delta") {
                b.component = 2;
            } else {
                r.fail("\"mouse\" for " + std::string(actionTypeName(type)) + " must be " + (type == ActionType::Axis1D ? "\"x\" or \"y\"" : "\"delta\"") +
                       ", got \"" + name + "\"");
            }
        }
    } else if (r.has("gamepad")) {
        if (type != ActionType::Button) {
            badForType("gamepad");
        }
        b.kind = ActionBinding::Kind::GamepadButton;
        const std::string name = r.text("gamepad");
        if (!parseGamepadButton(name, b.gamepadButton)) {
            r.fail("unknown gamepad button \"" + name + "\"");
        }
    } else if (r.has("keys")) {
        if (type == ActionType::Button) {
            badForType("keys");
        }
        const Reader k(r.at("keys"), where + ", \"keys\"");
        const bool oneD = type == ActionType::Axis1D;
        const char *const names1[] = {"negative", "positive"};
        const char *const names2[] = {"up", "down", "left", "right"};
        const int count = oneD ? 2 : 4;
        b.kind = oneD ? ActionBinding::Kind::Keys1D : ActionBinding::Kind::Keys2D;
        for (const auto &item : r.at("keys").items()) {
            bool known = false;
            for (int i = 0; i < count; ++i) {
                known = known || item.key() == (oneD ? names1[i] : names2[i]);
            }
            if (!known) {
                k.fail("unknown direction \"" + item.key() + "\"");
            }
        }
        bool any = false;
        for (int i = 0; i < count; ++i) {
            const char *name = oneD ? names1[i] : names2[i];
            if (k.has(name)) {
                b.keys[static_cast<size_t>(i)] = keyField(k, k.text(name));
                b.keyUsed[static_cast<size_t>(i)] = true;
                any = true;
            }
        }
        if (!any) {
            k.fail("needs at least one direction");
        }
    } else if (r.has("wheel")) {
        if (type == ActionType::Button) {
            badForType("wheel");
        }
        b.kind = ActionBinding::Kind::Wheel;
        const std::string n = lower(r.text("wheel"));
        if (type == ActionType::Axis1D && (n == "x" || n == "y")) {
            b.component = n == "x" ? 0 : 1;
        } else if (type == ActionType::Axis2D && n == "both") {
            b.component = 2;
        } else {
            r.fail("\"wheel\" for " + std::string(actionTypeName(type)) + " must be " + (type == ActionType::Axis1D ? "\"x\" or \"y\"" : "\"both\"") +
                   ", got \"" + r.text("wheel") + "\"");
        }
    } else if (r.has("trigger")) {
        if (type != ActionType::Axis1D) {
            badForType("trigger");
        }
        b.kind = ActionBinding::Kind::Trigger;
        const std::string n = lower(r.text("trigger"));
        if (n != "left" && n != "right") {
            r.fail("\"trigger\" must be \"Left\" or \"Right\", got \"" + r.text("trigger") + "\"");
        }
        b.gamepadAxis = n == "left" ? GamepadAxis::LeftTrigger : GamepadAxis::RightTrigger;
    } else if (r.has("axis")) {
        if (type != ActionType::Axis1D) {
            badForType("axis");
        }
        b.kind = ActionBinding::Kind::GamepadAxis;
        const std::string name = r.text("axis");
        if (!parseGamepadAxis(name, b.gamepadAxis)) {
            r.fail("unknown gamepad axis \"" + name + "\"");
        }
    } else if (r.has("stick")) {
        if (type != ActionType::Axis2D) {
            badForType("stick");
        }
        b.kind = ActionBinding::Kind::Stick;
        const std::string n = lower(r.text("stick"));
        if (n != "left" && n != "right") {
            r.fail("\"stick\" must be \"Left\" or \"Right\", got \"" + r.text("stick") + "\"");
        }
        b.gamepadAxis = n == "left" ? GamepadAxis::LeftX : GamepadAxis::RightX;
    } else {
        r.fail("no binding form; use one of key, mouse, gamepad, keys, wheel, trigger, axis, stick");
    }
    return b;
}

ActionDef parseAction(const json &node, const std::string &where) {
    Reader r(node, where);
    ActionDef def;
    def.name = r.text("name");
    const std::string here = where + " \"" + def.name + "\"";
    const Reader named(node, here);
    if (def.name.empty()) {
        named.fail("the name is empty");
    }
    const std::string type = lower(r.text("type"));
    if (type == "button") {
        def.type = ActionType::Button;
    } else if (type == "axis1d") {
        def.type = ActionType::Axis1D;
    } else if (type == "axis2d") {
        def.type = ActionType::Axis2D;
    } else {
        named.fail("unknown type \"" + type + "\" (button, axis1d, axis2d)");
    }
    def.clamp = named.boolean("clamp", true);
    if (!named.has("bindings") || !node.at("bindings").is_array()) {
        named.fail("\"bindings\" must be an array");
    }
    int index = 0;
    for (const json &b : node.at("bindings")) {
        def.bindings.push_back(parseBinding(b, def.type, here + ", binding " + std::to_string(index)));
        ++index;
    }
    return def;
}

} // namespace

std::optional<ActionMap> ActionMap::parse(std::string_view text, std::string_view sourceName, std::string *error) {
    STOK_PROFILE_ZONE("ActionMap::parse");
    const std::string source(sourceName);
    auto fail = [&](const std::string &message) -> std::optional<ActionMap> {
        if (error != nullptr) {
            *error = source + ": " + message;
        }
        return std::nullopt;
    };
    const json root = json::parse(text.begin(), text.end(), nullptr, false);
    if (root.is_discarded()) {
        return fail("not valid JSON");
    }
    try {
        const Reader top(root, "the file");
        if (top.has("version") && top.integer("version", 1) != 1) {
            top.fail("unsupported version " + std::to_string(top.integer("version", 1)));
        }
        if (!top.has("contexts") || !root.at("contexts").is_array()) {
            top.fail("\"contexts\" must be an array");
        }
        ActionMap map;
        for (const json &node : root.at("contexts")) {
            const std::string index = "context " + std::to_string(map.contexts_.size());
            Reader r(node, index);
            ContextDef context;
            context.name = r.text("name");
            const std::string here = "context \"" + context.name + "\"";
            const Reader named(node, here);
            if (context.name.empty()) {
                named.fail("the name is empty");
            }
            for (const ContextDef &other : map.contexts_) {
                if (other.name == context.name) {
                    named.fail("defined twice");
                }
            }
            context.priority = named.integer("priority", 0);
            context.blocking = named.boolean("blocking", false);
            context.enabled = named.boolean("enabled", true);
            if (!named.has("actions") || !node.at("actions").is_array()) {
                named.fail("\"actions\" must be an array");
            }
            const int contextIndex = static_cast<int>(map.contexts_.size());
            for (const json &actionNode : node.at("actions")) {
                ActionDef def = parseAction(actionNode, here + ", action");
                if (map.find(def.name) != NO_ACTION) {
                    named.fail("action \"" + def.name + "\" is defined twice (action names are unique in the whole file)");
                }
                def.context = contextIndex;
                context.actions.push_back(static_cast<ActionId>(map.actions_.size()));
                map.actions_.push_back(std::move(def));
            }
            map.contexts_.push_back(std::move(context));
        }
        map.order_.resize(map.contexts_.size());
        for (size_t i = 0; i < map.order_.size(); ++i) {
            map.order_[i] = static_cast<int>(i);
        }
        std::stable_sort(map.order_.begin(), map.order_.end(),
                         [&](int a, int b) { return map.contexts_[static_cast<size_t>(a)].priority > map.contexts_[static_cast<size_t>(b)].priority; });
        for (const ActionDef &def : map.actions_) {
            map.defaults_.push_back(def.bindings);
        }
        return map;
    } catch (const ParseError &e) {
        return fail(e.message);
    }
}

namespace {

bool isPrimaryKind(const ActionBinding &b) { return b.kind == ActionBinding::Kind::Key || b.kind == ActionBinding::Kind::MouseButton; }

const ActionBinding *primaryOf(const std::vector<ActionBinding> &bindings) {
    for (const ActionBinding &b : bindings) {
        if (isPrimaryKind(b)) {
            return &b;
        }
    }
    return nullptr;
}

bool samePrimary(const ActionBinding *a, const ActionBinding *b) {
    if (a == nullptr || b == nullptr) {
        return a == b;
    }
    return a->kind == b->kind && (a->kind == ActionBinding::Kind::Key ? a->key == b->key : a->mouseButton == b->mouseButton);
}

} // namespace

bool ActionMap::rebindButton(std::string_view action, const ActionBinding &binding, std::string *error) {
    const ActionId id = find(action);
    const auto fail = [&](const std::string &message) {
        if (error != nullptr) {
            *error = message;
        }
        return false;
    };
    if (id == NO_ACTION) {
        return fail("unknown action \"" + std::string(action) + "\"");
    }
    ActionDef &def = actions_[static_cast<size_t>(id)];
    if (def.type != ActionType::Button) {
        return fail("action \"" + def.name + "\" is not a button and cannot be rebound");
    }
    if (!isPrimaryKind(binding)) {
        return fail("only a key or a mouse button can be bound");
    }
    ActionBinding clean;
    clean.kind = binding.kind;
    clean.key = binding.key;
    clean.mouseButton = binding.mouseButton;
    for (ActionBinding &b : def.bindings) {
        if (isPrimaryKind(b)) {
            b = clean;
            return true;
        }
    }
    def.bindings.insert(def.bindings.begin(), clean);
    return true;
}

void ActionMap::resetBindings() {
    for (size_t i = 0; i < actions_.size() && i < defaults_.size(); ++i) {
        actions_[i].bindings = defaults_[i];
    }
}

std::string ActionMap::primaryBindingName(std::string_view action) const {
    const ActionId id = find(action);
    if (id == NO_ACTION) {
        return {};
    }
    const ActionBinding *b = primaryOf(actions_[static_cast<size_t>(id)].bindings);
    if (b == nullptr) {
        return {};
    }
    return b->kind == ActionBinding::Kind::Key ? std::string(keyName(b->key)) : "Mouse " + std::string(mouseButtonName(b->mouseButton));
}

std::string ActionMap::overridesJson() const {
    json bindings = json::object();
    for (size_t i = 0; i < actions_.size() && i < defaults_.size(); ++i) {
        if (actions_[i].type != ActionType::Button) {
            continue;
        }
        const ActionBinding *now = primaryOf(actions_[i].bindings);
        if (now == nullptr || samePrimary(now, primaryOf(defaults_[i]))) {
            continue;
        }
        bindings[actions_[i].name] = now->kind == ActionBinding::Kind::Key ? json{{"key", keyName(now->key)}} : json{{"mouse", mouseButtonName(now->mouseButton)}};
    }
    return json{{"version", 1}, {"bindings", bindings}}.dump(2) + "\n";
}

bool ActionMap::applyOverrides(std::string_view text, std::string_view sourceName, std::string *error) {
    STOK_PROFILE_ZONE("ActionMap::applyOverrides");
    const std::string source(sourceName);
    const auto fail = [&](const std::string &message) {
        if (error != nullptr) {
            *error = source + ": " + message;
        }
        return false;
    };
    const json root = json::parse(text.begin(), text.end(), nullptr, false);
    if (root.is_discarded() || !root.is_object()) {
        return fail("not valid JSON");
    }
    if (root.value("version", 1) != 1) {
        return fail("unsupported version");
    }
    if (!root.contains("bindings") || !root.at("bindings").is_object()) {
        return fail("\"bindings\" must be an object");
    }
    std::vector<std::pair<std::string, ActionBinding>> parsed;
    for (const auto &[name, node] : root.at("bindings").items()) {
        ActionBinding b;
        if (node.is_object() && node.contains("key") && node.at("key").is_string()) {
            b.kind = ActionBinding::Kind::Key;
            if (!parseKey(node.at("key").get<std::string>(), b.key)) {
                return fail("action \"" + name + "\": unknown key \"" + node.at("key").get<std::string>() + "\"");
            }
        } else if (node.is_object() && node.contains("mouse") && node.at("mouse").is_string()) {
            b.kind = ActionBinding::Kind::MouseButton;
            if (!parseMouseButton(node.at("mouse").get<std::string>(), b.mouseButton)) {
                return fail("action \"" + name + "\": unknown mouse button \"" + node.at("mouse").get<std::string>() + "\"");
            }
        } else {
            return fail("action \"" + name + "\": needs {\"key\": ...} or {\"mouse\": ...}");
        }
        const ActionId id = find(name);
        if (id == NO_ACTION || actions_[static_cast<size_t>(id)].type != ActionType::Button) {
            return fail("\"" + name + "\" is not a button action of this project");
        }
        parsed.emplace_back(name, b);
    }
    for (const auto &[name, b] : parsed) {
        rebindButton(name, b, nullptr);
    }
    return true;
}

std::optional<ActionMap> ActionMap::load(const std::filesystem::path &path, std::string *error) {
    STOK_PROFILE_ZONE("ActionMap::load");
    std::ifstream file(path, std::ios::binary);
    if (!file) {
        if (error != nullptr) {
            *error = path.string() + ": cannot open the file";
        }
        return std::nullopt;
    }
    std::stringstream buffer;
    buffer << file.rdbuf();
    auto map = parse(buffer.str(), path.string(), error);
    if (map) {
        STOK_LOG_INFO(InputActions, "loaded {}: {} contexts, {} actions", path.string(), map->contexts().size(), map->actions().size());
    }
    return map;
}

ActionId ActionMap::find(std::string_view action) const {
    for (size_t i = 0; i < actions_.size(); ++i) {
        if (actions_[i].name == action) {
            return static_cast<ActionId>(i);
        }
    }
    return NO_ACTION;
}

int ActionMap::findContext(std::string_view context) const {
    for (size_t i = 0; i < contexts_.size(); ++i) {
        if (contexts_[i].name == context) {
            return static_cast<int>(i);
        }
    }
    return -1;
}

// ---------------------------------------------------------------------------------------------------------------------

ActionState::ActionState(const ActionMap &map) : map_(&map), values_(map.actions().size()) {
    for (const ContextDef &c : map.contexts()) {
        contextEnabled_.push_back(c.enabled);
    }
    recomputeActive();
}

bool ActionState::setContextEnabled(std::string_view context, bool enabled) {
    const int index = map_->findContext(context);
    if (index < 0) {
        return false;
    }
    if (contextEnabled_[static_cast<size_t>(index)] != enabled) {
        contextEnabled_[static_cast<size_t>(index)] = enabled;
        ++stats_.contextChanges;
        recomputeActive();
    }
    return true;
}

bool ActionState::contextEnabled(std::string_view context) const {
    const int index = map_->findContext(context);
    return index >= 0 && contextEnabled_[static_cast<size_t>(index)];
}

void ActionState::recomputeActive() {
    actionActive_.assign(map_->actions().size(), false);
    bool blocked = false;
    for (const int c : map_->evaluationOrder()) {
        if (blocked || !contextEnabled_[static_cast<size_t>(c)]) {
            continue;
        }
        for (const ActionId a : map_->contexts()[static_cast<size_t>(c)].actions) {
            actionActive_[static_cast<size_t>(a)] = true;
        }
        blocked = map_->contexts()[static_cast<size_t>(c)].blocking;
    }
}

bool ActionState::actionActive(ActionId action) const {
    return action >= 0 && static_cast<size_t>(action) < actionActive_.size() && actionActive_[static_cast<size_t>(action)];
}

ActionId ActionState::lookup(std::string_view action) const {
    const ActionId id = map_->find(action);
    if (id == NO_ACTION && !warnedUnknown_) {
        warnedUnknown_ = true;
        STOK_LOG_WARN(InputActions, "unknown action \"{}\" queried (it reads as released and zero; further unknown names are not reported)", action);
    }
    return id;
}

namespace {

// the gamepad with the largest reading wins, so a second pad never cancels the first
float strongest(const InputState &input, GamepadAxis axis) {
    float best = 0.0f;
    for (int pad = 0; pad < MAX_GAMEPADS; ++pad) {
        if (!input.gamepadConnected(pad)) {
            continue;
        }
        float v = 0.0f;
        switch (axis) {
        case GamepadAxis::LeftX: v = input.leftStick(pad).x; break;
        case GamepadAxis::LeftY: v = input.leftStick(pad).y; break;
        case GamepadAxis::RightX: v = input.rightStick(pad).x; break;
        case GamepadAxis::RightY: v = input.rightStick(pad).y; break;
        case GamepadAxis::LeftTrigger: v = input.leftTrigger(pad); break;
        case GamepadAxis::RightTrigger: v = input.rightTrigger(pad); break;
        case GamepadAxis::Count_: break;
        }
        if (std::abs(v) > std::abs(best)) {
            best = v;
        }
    }
    return best;
}

StickValue strongestStick(const InputState &input, bool left) {
    StickValue best;
    for (int pad = 0; pad < MAX_GAMEPADS; ++pad) {
        if (!input.gamepadConnected(pad)) {
            continue;
        }
        const StickValue s = left ? input.leftStick(pad) : input.rightStick(pad);
        if (s.x * s.x + s.y * s.y > best.x * best.x + best.y * best.y) {
            best = s;
        }
    }
    return best;
}

template <typename Fn> bool anyPad(Fn fn) {
    for (int pad = 0; pad < MAX_GAMEPADS; ++pad) {
        if (fn(pad)) {
            return true;
        }
    }
    return false;
}

} // namespace

void ActionState::update(const InputState &input) {
    STOK_PROFILE_ZONE("ActionState::update");
    ++stats_.updates;
    const auto &actions = map_->actions();
    for (size_t i = 0; i < actions.size(); ++i) {
        const ActionDef &def = actions[i];
        Value &v = values_[i];
        const bool wasDown = v.down;
        v = Value{};
        if (!actionActive_[i]) {
            ++stats_.blockedActions;
            v.released = wasDown; // switched off while held
            continue;
        }
        bool rawPressed = false, rawReleased = false;
        float x = 0.0f, y = 0.0f;
        for (const ActionBinding &b : def.bindings) {
            using K = ActionBinding::Kind;
            bool contributed = false;
            switch (b.kind) {
            case K::Key:
                v.down = v.down || input.down(b.key);
                rawPressed = rawPressed || input.pressed(b.key);
                rawReleased = rawReleased || input.released(b.key);
                contributed = input.down(b.key);
                break;
            case K::MouseButton:
                v.down = v.down || input.down(b.mouseButton);
                rawPressed = rawPressed || input.pressed(b.mouseButton);
                rawReleased = rawReleased || input.released(b.mouseButton);
                contributed = input.down(b.mouseButton);
                break;
            case K::GamepadButton: {
                const bool d = anyPad([&](int p) { return input.down(p, b.gamepadButton); });
                v.down = v.down || d;
                rawPressed = rawPressed || anyPad([&](int p) { return input.pressed(p, b.gamepadButton); });
                rawReleased = rawReleased || anyPad([&](int p) { return input.released(p, b.gamepadButton); });
                contributed = d;
                break;
            }
            case K::Keys1D: {
                const float n = b.keyUsed[0] && input.down(b.keys[0]) ? 1.0f : 0.0f;
                const float p = b.keyUsed[1] && input.down(b.keys[1]) ? 1.0f : 0.0f;
                const float add = (p - n) * b.scale;
                x += add;
                contributed = add != 0.0f;
                break;
            }
            case K::Keys2D: {
                auto k = [&](size_t n) { return b.keyUsed[n] && input.down(b.keys[n]) ? 1.0f : 0.0f; };
                const float ax = (k(3) - k(2)) * b.scale;
                const float ay = (k(0) - k(1)) * b.scale * (b.invertY ? -1.0f : 1.0f);
                x += ax;
                y += ay;
                contributed = ax != 0.0f || ay != 0.0f;
                break;
            }
            case K::Wheel:
                if (def.type == ActionType::Axis1D) {
                    x += (b.component == 0 ? input.wheelX() : input.wheelY()) * b.scale;
                } else {
                    x += input.wheelX() * b.scale;
                    y += input.wheelY() * b.scale * (b.invertY ? -1.0f : 1.0f);
                }
                contributed = input.wheelX() != 0.0f || input.wheelY() != 0.0f;
                break;
            case K::Trigger:
            case K::GamepadAxis: {
                const float a = strongest(input, b.gamepadAxis) * b.scale;
                x += a;
                contributed = a != 0.0f;
                break;
            }
            case K::MouseMotion:
                if (def.type == ActionType::Axis1D) {
                    x += (b.component == 0 ? input.mouseDeltaX() : input.mouseDeltaY()) * b.scale;
                } else {
                    x += input.mouseDeltaX() * b.scale;
                    y += input.mouseDeltaY() * b.scale * (b.invertY ? -1.0f : 1.0f);
                }
                contributed = input.mouseDeltaX() != 0.0f || input.mouseDeltaY() != 0.0f;
                break;
            case K::Stick: {
                const StickValue s = strongestStick(input, b.gamepadAxis == GamepadAxis::LeftX);
                x += s.x * b.scale;
                y += s.y * b.scale * (b.invertY ? -1.0f : 1.0f);
                contributed = s.x != 0.0f || s.y != 0.0f;
                break;
            }
            }
            if (contributed) {
                ++stats_.activeBindings;
            }
        }
        if (def.type == ActionType::Button) {
            v.pressed = rawPressed && !wasDown;
            v.released = (rawReleased || wasDown) && !v.down && (wasDown || rawPressed);
            v.x = v.down ? 1.0f : 0.0f;
            if (v.pressed) {
                ++stats_.buttonPresses;
            }
        } else if (def.type == ActionType::Axis1D) {
            v.x = def.clamp ? std::clamp(x, -1.0f, 1.0f) : x;
        } else {
            if (def.clamp) {
                const float length = std::sqrt(x * x + y * y);
                if (length > 1.0f) {
                    x /= length;
                    y /= length;
                }
            }
            v.x = x;
            v.y = y;
        }
    }
}

bool ActionState::down(ActionId a) const { return a >= 0 && static_cast<size_t>(a) < values_.size() && values_[static_cast<size_t>(a)].down; }
bool ActionState::pressed(ActionId a) const { return a >= 0 && static_cast<size_t>(a) < values_.size() && values_[static_cast<size_t>(a)].pressed; }
bool ActionState::released(ActionId a) const { return a >= 0 && static_cast<size_t>(a) < values_.size() && values_[static_cast<size_t>(a)].released; }
float ActionState::value(ActionId a) const { return a >= 0 && static_cast<size_t>(a) < values_.size() ? values_[static_cast<size_t>(a)].x : 0.0f; }
StickValue ActionState::vec2(ActionId a) const {
    if (a < 0 || static_cast<size_t>(a) >= values_.size()) {
        return {};
    }
    const Value &v = values_[static_cast<size_t>(a)];
    return {v.x, v.y};
}

bool ActionState::tickPressed(ActionId a, const TickInput &tick) const {
    if (!actionActive(a) || map_->actions()[static_cast<size_t>(a)].type != ActionType::Button) {
        return false;
    }
    for (const ActionBinding &b : map_->actions()[static_cast<size_t>(a)].bindings) {
        using K = ActionBinding::Kind;
        if ((b.kind == K::Key && tick.pressed(b.key)) || (b.kind == K::MouseButton && tick.pressed(b.mouseButton)) ||
            (b.kind == K::GamepadButton && anyPad([&](int p) { return tick.gamepadButtonPressed(p, b.gamepadButton); }))) {
            return true;
        }
    }
    return false;
}

bool ActionState::tickReleased(ActionId a, const TickInput &tick) const {
    if (!actionActive(a) || map_->actions()[static_cast<size_t>(a)].type != ActionType::Button) {
        return false;
    }
    for (const ActionBinding &b : map_->actions()[static_cast<size_t>(a)].bindings) {
        using K = ActionBinding::Kind;
        if ((b.kind == K::Key && tick.released(b.key)) || (b.kind == K::MouseButton && tick.released(b.mouseButton)) ||
            (b.kind == K::GamepadButton && anyPad([&](int p) { return tick.gamepadButtonReleased(p, b.gamepadButton); }))) {
            return true;
        }
    }
    return false;
}

} // namespace stok
