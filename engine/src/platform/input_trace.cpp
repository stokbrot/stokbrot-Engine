#include "stok/platform/input_trace.hpp"

#include <nlohmann/json.hpp>

#include <fstream>

namespace stok {

namespace {

using nlohmann::json;

template <size_t N, typename Enum, typename NameFn>
json namesOf(const std::bitset<N> &bits, NameFn name) {
    json list = json::array();
    for (size_t i = 0; i < N; ++i) {
        if (bits[i]) {
            list.push_back(name(static_cast<Enum>(i)));
        }
    }
    return list;
}

json keyNames(const std::bitset<KEY_COUNT> &bits) { return namesOf<KEY_COUNT, Key>(bits, keyName); }
json mouseNames(const std::bitset<MOUSE_BUTTON_COUNT> &bits) { return namesOf<MOUSE_BUTTON_COUNT, MouseButton>(bits, mouseButtonName); }
json padButtonNames(const std::bitset<GAMEPAD_BUTTON_COUNT> &bits) { return namesOf<GAMEPAD_BUTTON_COUNT, GamepadButton>(bits, gamepadButtonName); }

json stick(const StickValue &value) { return json::array({value.x, value.y}); }

} // namespace

void InputTrace::recordTick(const TickInput &edges) { pendingTicks_.push_back(edges); }

void InputTrace::recordFrame(int64_t frame, const InputState &state) {
    if (frames_.size() >= maxFrames_) {
        truncated_ = true;
        pendingTicks_.clear();
        return;
    }

    json keysDown = json::array(), keysPressed = json::array(), keysReleased = json::array();
    for (int i = 0; i < KEY_COUNT; ++i) {
        const Key key = static_cast<Key>(i);
        if (state.down(key)) keysDown.push_back(keyName(key));
        if (state.pressed(key)) keysPressed.push_back(keyName(key));
        if (state.released(key)) keysReleased.push_back(keyName(key));
    }
    json mouseDown = json::array(), mousePressed = json::array(), mouseReleased = json::array();
    for (int i = 0; i < MOUSE_BUTTON_COUNT; ++i) {
        const MouseButton button = static_cast<MouseButton>(i);
        if (state.down(button)) mouseDown.push_back(mouseButtonName(button));
        if (state.pressed(button)) mousePressed.push_back(mouseButtonName(button));
        if (state.released(button)) mouseReleased.push_back(mouseButtonName(button));
    }

    json pads = json::array();
    for (int pad = 0; pad < MAX_GAMEPADS; ++pad) {
        if (!state.gamepadConnected(pad)) {
            continue;
        }
        json down = json::array(), pressed = json::array(), released = json::array();
        for (int i = 0; i < GAMEPAD_BUTTON_COUNT; ++i) {
            const GamepadButton button = static_cast<GamepadButton>(i);
            if (state.down(pad, button)) down.push_back(gamepadButtonName(button));
            if (state.pressed(pad, button)) pressed.push_back(gamepadButtonName(button));
            if (state.released(pad, button)) released.push_back(gamepadButtonName(button));
        }
        pads.push_back({{"pad", pad}, {"down", down}, {"pressed", pressed}, {"released", released},
                        {"leftStick", stick(state.leftStick(pad))}, {"rightStick", stick(state.rightStick(pad))},
                        {"leftTrigger", state.leftTrigger(pad)}, {"rightTrigger", state.rightTrigger(pad)}});
    }

    json ticks = json::array();
    for (const TickInput &edges : pendingTicks_) {
        json tickPads = json::array();
        for (int pad = 0; pad < MAX_GAMEPADS; ++pad) {
            const auto &pressed = edges.gamepadPressed[static_cast<size_t>(pad)];
            const auto &released = edges.gamepadReleased[static_cast<size_t>(pad)];
            if (pressed.any() || released.any()) {
                tickPads.push_back({{"pad", pad}, {"pressed", padButtonNames(pressed)}, {"released", padButtonNames(released)}});
            }
        }
        ticks.push_back({{"keysPressed", keyNames(edges.keysPressed)}, {"keysReleased", keyNames(edges.keysReleased)},
                         {"mousePressed", mouseNames(edges.mousePressed)}, {"mouseReleased", mouseNames(edges.mouseReleased)},
                         {"gamepads", tickPads}});
    }
    pendingTicks_.clear();

    const json entry = {
        {"frame", frame},
        {"keysDown", keysDown}, {"keysPressed", keysPressed}, {"keysReleased", keysReleased},
        {"mouse", {{"down", mouseDown}, {"pressed", mousePressed}, {"released", mouseReleased},
                   {"dx", state.mouseDeltaX()}, {"dy", state.mouseDeltaY()}, {"wheelX", state.wheelX()}, {"wheelY", state.wheelY()},
                   {"x", state.mouseX()}, {"y", state.mouseY()}}},
        {"gamepads", pads},
        {"ticks", ticks},
    };
    frames_.push_back(entry.dump());
}

bool InputTrace::writeJson(const std::filesystem::path &path, std::string *error) const {
    auto fail = [&](const std::string &message) {
        if (error) {
            *error = message;
        }
        return false;
    };
    std::error_code ec;
    if (path.has_parent_path()) {
        std::filesystem::create_directories(path.parent_path(), ec);
        if (ec) {
            return fail("cannot create folder " + path.parent_path().string() + ": " + ec.message());
        }
    }
    std::ofstream file(path, std::ios::binary | std::ios::trunc);
    if (!file) {
        return fail("cannot open " + path.string() + " for writing");
    }
    file << "{\"schemaVersion\":1,\"truncated\":" << (truncated_ ? "true" : "false") << ",\"frames\":[";
    for (size_t i = 0; i < frames_.size(); ++i) {
        file << (i ? ",\n" : "\n") << frames_[i];
    }
    file << "\n]}\n";
    file.flush();
    if (!file) {
        return fail("failed while writing " + path.string());
    }
    return true;
}

} // namespace stok
