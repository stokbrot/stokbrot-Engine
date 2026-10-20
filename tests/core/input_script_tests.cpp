#include "stok/platform/input_script.hpp"

#include <doctest/doctest.h>

#include <filesystem>
#include <fstream>
#include <string>

namespace {

using namespace stok;

bool contains(const std::string &text, const std::string &part) { return text.find(part) != std::string::npos; }

// parses `json`; on failure returns the error text instead (prefixed with "ERROR:")
std::string errorOf(const std::string &json) {
    std::string error;
    const auto script = InputScript::parse(json, "test.json", &error);
    return script ? std::string() : error;
}

std::string wrapEvent(const std::string &event) { return "{\"events\": [" + event + "]}"; }

} // namespace

TEST_CASE("InputScript: a full script parses into the events it describes") {
    const std::string json = R"({
      "version": 1,
      "events": [
        { "frame": 0, "type": "key_down", "key": "W" },
        { "frame": 3, "type": "key_up", "key": "w" },
        { "frame": 4, "type": "mouse_move", "dx": 5, "dy": -2 },
        { "frame": 4, "type": "mouse_move", "dx": 1, "dy": 1, "x": 100, "y": 200 },
        { "frame": 4, "type": "mouse_wheel", "dx": 0, "dy": 1 },
        { "frame": 5, "type": "mouse_down", "button": "Left" },
        { "frame": 6, "type": "mouse_up", "button": "left" },
        { "frame": 0, "type": "gamepad_connected", "pad": 1 },
        { "frame": 1, "type": "gamepad_axis", "pad": 1, "axis": "LeftX", "value": 0.75 },
        { "frame": 1, "type": "gamepad_axis", "pad": 1, "axis": "RightTrigger", "value": 1 },
        { "frame": 2, "type": "gamepad_down", "pad": 1, "button": "South" },
        { "frame": 2, "type": "gamepad_up", "pad": 1, "button": "south" },
        { "frame": 8, "type": "gamepad_disconnected", "pad": 1 },
        { "frame": 9, "type": "focus_lost" }
      ] })";
    std::string error;
    const auto script = InputScript::parse(json, "test.json", &error);
    REQUIRE_MESSAGE(script.has_value(), error);
    CHECK(script->eventCount() == 14);
    CHECK(script->lastFrame() == 9);

    const auto frame0 = script->eventsFor(0); // file order is kept within a frame: key_down first, then the pad
    REQUIRE(frame0.size() == 2);
    CHECK(frame0[0].event.type == InputEventType::KeyDown);
    CHECK(frame0[0].event.key == Key::W);
    CHECK(frame0[1].event.type == InputEventType::GamepadConnected);
    CHECK(frame0[1].event.gamepad == 1);

    const auto frame4 = script->eventsFor(4);
    REQUIRE(frame4.size() == 3);
    CHECK(frame4[0].event.dx == 5);
    CHECK(frame4[0].event.dy == -2);
    CHECK_FALSE(frame4[0].event.hasPosition);
    CHECK(frame4[1].event.hasPosition);
    CHECK(frame4[1].event.x == 100);
    CHECK(frame4[1].event.y == 200);
    CHECK(frame4[2].event.type == InputEventType::MouseWheel);

    const auto frame1 = script->eventsFor(1);
    REQUIRE(frame1.size() == 2);
    CHECK(frame1[0].event.gamepadAxis == GamepadAxis::LeftX);
    CHECK(frame1[0].event.value == doctest::Approx(0.75f));
    CHECK(frame1[1].event.gamepadAxis == GamepadAxis::RightTrigger);
    CHECK(frame1[1].event.value == 1.0f);

    CHECK(script->eventsFor(3)[0].event.type == InputEventType::KeyUp); // names are case-insensitive
    CHECK(script->eventsFor(6)[0].event.mouseButton == MouseButton::Left);
    CHECK(script->eventsFor(2)[0].event.gamepadButton == GamepadButton::South);
    CHECK(script->eventsFor(9)[0].event.type == InputEventType::FocusLost);
}

TEST_CASE("InputScript: events are sorted by frame (stable) and eventsFor finds exactly one frame") {
    std::string error;
    const auto script = InputScript::parse(R"({"events": [
        {"frame": 5, "type": "key_down", "key": "B"},
        {"frame": 2, "type": "key_down", "key": "A"},
        {"frame": 5, "type": "key_down", "key": "C"},
        {"frame": 2, "type": "key_down", "key": "D"} ]})", "x", &error);
    REQUIRE_MESSAGE(script.has_value(), error);
    REQUIRE(script->events().size() == 4);
    CHECK(script->events()[0].frame == 2);
    CHECK(script->events()[3].frame == 5);

    const auto two = script->eventsFor(2);
    REQUIRE(two.size() == 2);
    CHECK(two[0].event.key == Key::A); // file order inside the frame
    CHECK(two[1].event.key == Key::D);
    const auto five = script->eventsFor(5);
    REQUIRE(five.size() == 2);
    CHECK(five[0].event.key == Key::B);
    CHECK(five[1].event.key == Key::C);

    CHECK(script->eventsFor(0).empty());   // before, between and after
    CHECK(script->eventsFor(3).empty());
    CHECK(script->eventsFor(6).empty());
    CHECK(script->eventsFor(-1).empty());
    CHECK(script->eventsFor(1'000'000'000).empty());
    CHECK(script->lastFrame() == 5);
}

TEST_CASE("InputScript: an empty script is valid") {
    std::string error;
    const auto script = InputScript::parse(R"({"events": []})", "x", &error);
    REQUIRE_MESSAGE(script.has_value(), error);
    CHECK(script->eventCount() == 0);
    CHECK(script->lastFrame() == -1);
    CHECK(script->eventsFor(0).empty());
}

TEST_CASE("InputScript: defaults and optional fields") {
    std::string error;
    const auto script = InputScript::parse(R"({"events": [
        {"frame": 0, "type": "mouse_move"},
        {"frame": 0, "type": "gamepad_connected"},
        {"frame": 0, "type": "mouse_move", "dx": 1.5, "extra_field": "ignored"} ]})", "x", &error);
    REQUIRE_MESSAGE(script.has_value(), error);
    const auto events = script->eventsFor(0);
    REQUIRE(events.size() == 3);
    CHECK(events[0].event.dx == 0.0f);
    CHECK(events[0].event.dy == 0.0f);
    CHECK(events[1].event.gamepad == 0); // pad defaults to 0
    CHECK(events[2].event.dx == 1.5f);   // unknown fields are ignored (room for later versions)
}

TEST_CASE("InputScript: the whole file is rejected, with the index of the bad event") {
    struct Case {
        const char *event;
        const char *expected;
    };
    const Case cases[] = {
        {R"(5)", "events[0]: must be an object"},
        {R"({"type": "key_down", "key": "W"})", "events[0]: missing field \"frame\""},
        {R"({"frame": -1, "type": "key_down", "key": "W"})", "\"frame\" must be between 0"},
        {R"({"frame": 1.5, "type": "key_down", "key": "W"})", "\"frame\" must be an integer"},
        {R"({"frame": "3", "type": "key_down", "key": "W"})", "\"frame\" must be an integer"},
        {R"({"frame": 0, "key": "W"})", "missing field \"type\""},
        {R"({"frame": 0, "type": 7})", "\"type\" must be a string"},
        {R"({"frame": 0, "type": "key_press", "key": "W"})", "unknown type \"key_press\""},
        {R"({"frame": 0, "type": "key_down"})", "missing field \"key\""},
        {R"({"frame": 0, "type": "key_down", "key": "Wx"})", "unknown key \"Wx\""},
        {R"({"frame": 0, "type": "key_down", "key": 5})", "\"key\" must be a string"},
        {R"({"frame": 0, "type": "mouse_down", "button": "Fourth"})", "unknown mouse button \"Fourth\""},
        {R"({"frame": 0, "type": "mouse_down"})", "missing field \"button\""},
        {R"({"frame": 0, "type": "mouse_move", "dx": "far"})", "\"dx\" must be a number"},
        {R"({"frame": 0, "type": "mouse_move", "x": 5})", "\"x\" and \"y\" (the pointer position) must be given together"},
        {R"({"frame": 0, "type": "gamepad_connected", "pad": 4})", "\"pad\" must be between 0 and 3, got 4"},
        {R"({"frame": 0, "type": "gamepad_connected", "pad": -1})", "\"pad\" must be between 0 and 3"},
        {R"({"frame": 0, "type": "gamepad_connected", "pad": "one"})", "\"pad\" must be an integer"},
        {R"({"frame": 0, "type": "gamepad_axis", "axis": "Middle", "value": 0})", "unknown gamepad axis \"Middle\""},
        {R"({"frame": 0, "type": "gamepad_axis", "axis": "LeftX"})", "missing field \"value\""},
        {R"({"frame": 0, "type": "gamepad_axis", "axis": "LeftX", "value": 1.5})", "stick axis must be between -1 and 1"},
        {R"({"frame": 0, "type": "gamepad_axis", "axis": "LeftTrigger", "value": -0.1})", "trigger must be between 0 and 1"},
        {R"({"frame": 0, "type": "gamepad_down", "button": "Z"})", "unknown gamepad button \"Z\""},
    };
    for (const auto &c : cases) {
        CAPTURE(c.event);
        const std::string error = errorOf(wrapEvent(c.event));
        CHECK(contains(error, "test.json: events[0]:"));
        CHECK(contains(error, c.expected));
    }

    // the index points at the right event
    const std::string error = errorOf(R"({"events": [
        {"frame": 0, "type": "key_down", "key": "W"},
        {"frame": 1, "type": "key_down", "key": "S"},
        {"frame": 2, "type": "key_down", "key": "Nope"} ]})");
    CHECK(contains(error, "events[2]:"));
    CHECK(contains(error, "unknown key \"Nope\""));
}

TEST_CASE("InputScript: structural errors name the file") {
    CHECK(contains(errorOf("{ not json"), "test.json: invalid JSON"));
    CHECK(contains(errorOf(""), "invalid JSON"));
    CHECK(contains(errorOf("[]"), "expected an object with an \"events\" array"));
    CHECK(contains(errorOf("{}"), "expected an object with an \"events\" array"));
    CHECK(contains(errorOf(R"({"events": {}})"), "expected an object with an \"events\" array"));
    CHECK(contains(errorOf(R"({"version": 2, "events": []})"), "unsupported script \"version\""));
    CHECK(contains(errorOf(R"({"version": "1", "events": []})"), "unsupported script \"version\""));
    CHECK(errorOf(R"({"version": 1, "events": []})").empty());
}

TEST_CASE("InputScript: the error message lists the valid event types") {
    CHECK(contains(errorOf(wrapEvent(R"({"frame": 0, "type": "jump"})")), "key_down, key_up, mouse_down"));
}

TEST_CASE("InputScript: load reads files and reports missing ones") {
    const auto path = std::filesystem::temp_directory_path() / "stok_tests" / "input_script" / "ok.json";
    std::filesystem::create_directories(path.parent_path());
    std::ofstream(path) << R"({"events": [{"frame": 0, "type": "key_down", "key": "A"}]})";

    std::string error;
    const auto script = InputScript::load(path, &error);
    REQUIRE_MESSAGE(script.has_value(), error);
    CHECK(script->eventCount() == 1);

    CHECK_FALSE(InputScript::load(path.parent_path() / "missing.json", &error).has_value());
    CHECK(contains(error, "missing.json"));
    CHECK(contains(error, "cannot open"));
    CHECK_FALSE(InputScript::load(path.parent_path() / "missing.json", nullptr).has_value()); // error pointer is optional

    std::ofstream(path.parent_path() / "bad.json") << R"({"events": [{"frame": 0, "type": "key_down", "key": "Q?"}]})";
    CHECK_FALSE(InputScript::load(path.parent_path() / "bad.json", &error).has_value());
    CHECK(contains(error, "bad.json: events[0]:")); // the error names the real file
}
