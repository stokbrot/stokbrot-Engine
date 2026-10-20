#include "stok/platform/input.hpp"
#include "stok/platform/input_trace.hpp"

#include <doctest/doctest.h>
#include <nlohmann/json.hpp>

#include <filesystem>
#include <fstream>

namespace {

using namespace stok;
using nlohmann::json;

InputEvent keyDown(Key key) { InputEvent e; e.type = InputEventType::KeyDown; e.key = key; return e; }
InputEvent keyUp(Key key) { InputEvent e; e.type = InputEventType::KeyUp; e.key = key; return e; }

json writeAndRead(const InputTrace &trace, const char *name) {
    const auto path = std::filesystem::temp_directory_path() / "stok_tests" / "input_trace" / name;
    std::string error;
    REQUIRE_MESSAGE(trace.writeJson(path, &error), error);
    std::ifstream file(path);
    return json::parse(file);
}

} // namespace

TEST_CASE("InputTrace: frames record down, pressed and released, and what each tick consumed") {
    InputState input;
    InputTrace trace;

    // frame 0: W goes down, one tick runs and sees the press
    input.apply(keyDown(Key::W));
    trace.recordTick(input.consumeForTick());
    trace.recordFrame(0, input);
    input.endFrame();

    // frame 1: W stays down, no tick
    trace.recordFrame(1, input);
    input.endFrame();

    // frame 2: W up, Space pressed and released within the frame, two ticks
    input.apply(keyUp(Key::W));
    input.apply(keyDown(Key::Space));
    input.apply(keyUp(Key::Space));
    trace.recordTick(input.consumeForTick());
    trace.recordTick(input.consumeForTick()); // the second tick of the frame sees no edges
    trace.recordFrame(2, input);
    input.endFrame();

    CHECK(trace.frameCount() == 3);
    CHECK_FALSE(trace.truncated());
    const json doc = writeAndRead(trace, "frames.json");
    CHECK(doc["schemaVersion"] == 1);
    CHECK(doc["truncated"] == false);
    REQUIRE(doc["frames"].size() == 3);

    const json &f0 = doc["frames"][0];
    CHECK(f0["frame"] == 0);
    CHECK(f0["keysDown"] == json::array({"W"}));
    CHECK(f0["keysPressed"] == json::array({"W"}));
    CHECK(f0["keysReleased"].empty());
    REQUIRE(f0["ticks"].size() == 1);
    CHECK(f0["ticks"][0]["keysPressed"] == json::array({"W"}));

    const json &f1 = doc["frames"][1];
    CHECK(f1["keysDown"] == json::array({"W"}));
    CHECK(f1["keysPressed"].empty()); // held, not newly pressed
    CHECK(f1["ticks"].empty());       // no tick ran

    const json &f2 = doc["frames"][2];
    CHECK(f2["keysDown"].empty());
    CHECK(f2["keysReleased"] == json::array({"W", "Space"})); // names are listed in key order (W comes before Space)
    REQUIRE(f2["ticks"].size() == 2);
    CHECK(f2["ticks"][0]["keysPressed"] == json::array({"Space"}));
    CHECK(f2["ticks"][0]["keysReleased"].size() == 2);
    CHECK(f2["ticks"][1]["keysPressed"].empty());
    CHECK(f2["ticks"][1]["keysReleased"].empty());
}

TEST_CASE("InputTrace: mouse and gamepad state are recorded, and pads only while connected") {
    InputState input;
    InputTrace trace;
    InputEvent move;
    move.type = InputEventType::MouseMove;
    move.dx = 5;
    move.dy = -2;
    input.apply(move);
    InputEvent click;
    click.type = InputEventType::MouseButtonDown;
    click.mouseButton = MouseButton::Right;
    input.apply(click);
    InputEvent connect;
    connect.type = InputEventType::GamepadConnected;
    connect.gamepad = 1;
    input.apply(connect);
    InputEvent axis;
    axis.type = InputEventType::GamepadAxis;
    axis.gamepad = 1;
    axis.gamepadAxis = GamepadAxis::LeftX;
    axis.value = 1.0f;
    input.apply(axis);
    InputEvent button;
    button.type = InputEventType::GamepadButtonDown;
    button.gamepad = 1;
    button.gamepadButton = GamepadButton::East;
    input.apply(button);
    trace.recordTick(input.consumeForTick());
    trace.recordFrame(7, input);

    const json doc = writeAndRead(trace, "devices.json");
    const json &frame = doc["frames"][0];
    CHECK(frame["frame"] == 7);
    CHECK(frame["mouse"]["dx"] == 5);
    CHECK(frame["mouse"]["dy"] == -2);
    CHECK(frame["mouse"]["down"] == json::array({"Right"}));
    CHECK(frame["mouse"]["pressed"] == json::array({"Right"}));
    REQUIRE(frame["gamepads"].size() == 1); // only the connected one
    const json &pad = frame["gamepads"][0];
    CHECK(pad["pad"] == 1);
    CHECK(pad["down"] == json::array({"East"}));
    CHECK(pad["pressed"] == json::array({"East"}));
    CHECK(pad["leftStick"][0].get<float>() == doctest::Approx(1.0f));
    CHECK(pad["leftStick"][1].get<float>() == 0.0f);
    REQUIRE(frame["ticks"][0]["gamepads"].size() == 1);
    CHECK(frame["ticks"][0]["gamepads"][0]["pressed"] == json::array({"East"}));
    CHECK(frame["ticks"][0]["mousePressed"] == json::array({"Right"}));
}

TEST_CASE("InputTrace: an empty trace is valid JSON, and a very long one is cut off and says so") {
    {
        const InputTrace trace;
        const json doc = writeAndRead(trace, "empty.json");
        CHECK(doc["frames"].empty());
        CHECK(doc["truncated"] == false);
    }
    {
        InputState input;
        InputTrace trace(/*maxFrames=*/40); // a small cap: the default of 200,000 would take minutes under ASan
        for (int64_t i = 0; i < 45; ++i) {
            trace.recordFrame(i, input);
        }
        CHECK(trace.frameCount() == 40);
        CHECK(trace.truncated());
        const json doc = writeAndRead(trace, "truncated.json");
        CHECK(doc["truncated"] == true);
        CHECK(doc["frames"].size() == 40);
        CHECK(doc["frames"][39]["frame"] == 39); // the first frames are kept, the later ones dropped
        CHECK(InputTrace().truncated() == false);
        CHECK(InputTrace::DEFAULT_MAX_FRAMES == 200'000);
    }
}

TEST_CASE("InputTrace: an unwritable path reports why") {
    const auto blocker = std::filesystem::temp_directory_path() / "stok_tests" / "input_trace" / "blocker.txt";
    std::filesystem::create_directories(blocker.parent_path());
    std::ofstream(blocker) << "x";
    std::string error;
    CHECK_FALSE(InputTrace().writeJson(blocker / "sub" / "t.json", &error));
    CHECK_FALSE(error.empty());
    CHECK_FALSE(InputTrace().writeJson(blocker / "sub" / "t.json", nullptr));
}
