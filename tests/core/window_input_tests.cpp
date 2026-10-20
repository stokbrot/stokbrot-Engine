// The SDL side of the input layer: real SDL events go through the real translation into InputState.
// Windows are headless (SDL's dummy video driver) and the events are pushed with SDL_PushEvent.

#include "stok/platform/input.hpp"
#include "stok/platform/window.hpp"

#include <SDL3/SDL.h>
#include <doctest/doctest.h>

#include <memory>
#include <string>

namespace {

using namespace stok;

std::unique_ptr<Window> makeWindow() {
    std::string error;
    auto window = Window::create({.title = "input test", .width = 320, .height = 240, .headless = true}, &error);
    REQUIRE_MESSAGE(window != nullptr, error);
    return window;
}

void pushKey(SDL_Scancode scancode, bool down, bool repeat = false) {
    SDL_Event event{};
    event.type = down ? SDL_EVENT_KEY_DOWN : SDL_EVENT_KEY_UP;
    event.key.scancode = scancode;
    event.key.down = down;
    event.key.repeat = repeat;
    REQUIRE(SDL_PushEvent(&event));
}

void pushMouseButton(Uint8 button, bool down) {
    SDL_Event event{};
    event.type = down ? SDL_EVENT_MOUSE_BUTTON_DOWN : SDL_EVENT_MOUSE_BUTTON_UP;
    event.button.button = button;
    event.button.down = down;
    REQUIRE(SDL_PushEvent(&event));
}

void pushMouseMotion(float xrel, float yrel, float x = 0, float y = 0) {
    SDL_Event event{};
    event.type = SDL_EVENT_MOUSE_MOTION;
    event.motion.xrel = xrel;
    event.motion.yrel = yrel;
    event.motion.x = x;
    event.motion.y = y;
    REQUIRE(SDL_PushEvent(&event));
}

} // namespace

TEST_CASE("SDL input: every key translates from its physical scancode, and back") {
    auto window = makeWindow();
    InputState input;
    int checked = 0;
#define STOK_CHECK_KEY(id, name, sdl)                                                       \
    {                                                                                       \
        CAPTURE(name);                                                                      \
        pushKey(SDL_SCANCODE_##sdl, true);                                                  \
        Window::pollEvents(&input);                                                         \
        CHECK(input.down(Key::id));                                                         \
        CHECK(input.pressed(Key::id));                                                      \
        pushKey(SDL_SCANCODE_##sdl, false);                                                 \
        Window::pollEvents(&input);                                                         \
        CHECK_FALSE(input.down(Key::id));                                                   \
        CHECK(input.released(Key::id));                                                     \
        input.endFrame();                                                                   \
        ++checked;                                                                          \
    }
    STOK_KEY_LIST(STOK_CHECK_KEY)
#undef STOK_CHECK_KEY
    CHECK(checked == KEY_COUNT);
    CHECK(input.eventsApplied() == 2 * KEY_COUNT); // one down and one up each, nothing was dropped
}

TEST_CASE("SDL input: only the pressed key changes, the OS key repeat is not a new press, unknown keys are ignored") {
    auto window = makeWindow();
    InputState input;
    pushKey(SDL_SCANCODE_W, true);
    pushKey(SDL_SCANCODE_W, true, /*repeat=*/true); // held down: the OS sends repeats
    pushKey(SDL_SCANCODE_W, true, true);
    pushKey(SDL_SCANCODE_VOLUMEUP, true);           // a key that has no Key
    Window::pollEvents(&input);
    CHECK(input.down(Key::W));
    CHECK_FALSE(input.down(Key::A));
    CHECK(input.eventsApplied() == 1); // repeats and the unknown key never reached the state
    CHECK(input.consumeForTick().keysPressed.count() == 1);
}

TEST_CASE("SDL input: mouse buttons 1 to 5 map to Left, Middle, Right, X1, X2") {
    auto window = makeWindow();
    InputState input;
    const MouseButton expected[] = {MouseButton::Left, MouseButton::Middle, MouseButton::Right, MouseButton::X1, MouseButton::X2};
    for (Uint8 sdlButton = 1; sdlButton <= 5; ++sdlButton) {
        pushMouseButton(sdlButton, true);
        Window::pollEvents(&input);
        CAPTURE(static_cast<int>(sdlButton));
        for (int other = 0; other < MOUSE_BUTTON_COUNT; ++other) {
            CHECK(input.down(static_cast<MouseButton>(other)) == (other == sdlButton - 1));
        }
        CHECK(input.pressed(expected[sdlButton - 1]));
        pushMouseButton(sdlButton, false);
        Window::pollEvents(&input);
        CHECK(input.released(expected[sdlButton - 1]));
        input.endFrame();
    }
    pushMouseButton(6, true); // no such button
    Window::pollEvents(&input);
    for (int b = 0; b < MOUSE_BUTTON_COUNT; ++b) {
        CHECK_FALSE(input.down(static_cast<MouseButton>(b)));
    }
}

TEST_CASE("SDL input: raw mouse motion adds up, carries the pointer position, and the wheel scrolls") {
    auto window = makeWindow();
    InputState input;
    pushMouseMotion(5, -2, 100, 50);
    pushMouseMotion(3, 4, 103, 54);
    SDL_Event wheel{};
    wheel.type = SDL_EVENT_MOUSE_WHEEL;
    wheel.wheel.x = 0.0f;
    wheel.wheel.y = 2.0f;
    REQUIRE(SDL_PushEvent(&wheel));
    Window::pollEvents(&input);
    CHECK(input.mouseDeltaX() == 8);
    CHECK(input.mouseDeltaY() == 2);
    CHECK(input.mouseX() == 103);
    CHECK(input.mouseY() == 54);
    CHECK(input.wheelY() == 2);
    input.endFrame();
    CHECK(input.mouseDeltaX() == 0);
    CHECK(input.mouseX() == 103);
}

TEST_CASE("SDL input: losing the window focus releases held keys, so none stays stuck") {
    auto window = makeWindow();
    InputState input;
    pushKey(SDL_SCANCODE_LSHIFT, true);
    pushMouseButton(1, true);
    Window::pollEvents(&input);
    REQUIRE(input.down(Key::LeftShift));
    input.endFrame();
    input.consumeForTick();

    SDL_Event lost{};
    lost.type = SDL_EVENT_WINDOW_FOCUS_LOST;
    lost.window.windowID = window->id();
    REQUIRE(SDL_PushEvent(&lost));
    Window::pollEvents(&input);
    CHECK_FALSE(window->state().focused);
    CHECK_FALSE(input.down(Key::LeftShift));
    CHECK_FALSE(input.down(MouseButton::Left));
    const TickInput tick = input.consumeForTick();
    CHECK(tick.released(Key::LeftShift)); // the simulation is told as well
    CHECK(tick.released(MouseButton::Left));
}

TEST_CASE("SDL input: pumping without an InputState drops the input (a scripted run ignores real devices)") {
    auto window = makeWindow();
    InputState input;
    pushKey(SDL_SCANCODE_A, true);
    pushMouseMotion(9, 9);
    Window::pollEvents(nullptr);
    CHECK(input.eventsApplied() == 0);

    Window::pollEvents(&input); // the events are gone, not queued for later
    CHECK_FALSE(input.down(Key::A));
    CHECK(input.mouseDeltaX() == 0);
}

TEST_CASE("SDL input: relative mouse mode is switched on and off, and the answer is honest") {
    auto window = makeWindow();
    CHECK_FALSE(window->relativeMouseMode());
    const bool accepted = window->setRelativeMouseMode(true);
    // a real window accepts it; the dummy driver of a headless window may refuse. Either way the getter must agree.
    CHECK(window->relativeMouseMode() == accepted);
    if (!accepted) {
        MESSAGE("this video driver refused relative mouse mode (" << window->videoDriver() << ")");
    }
    CHECK(window->setRelativeMouseMode(false));
    CHECK_FALSE(window->relativeMouseMode());
}

TEST_CASE("SDL input: a virtual gamepad is opened, reports axes and buttons in our conventions, and can be unplugged") {
    auto window = makeWindow();
    InputState input;

    // SDL's virtual joystick lets us test the real gamepad path without hardware
    SDL_VirtualJoystickDesc desc;
    SDL_INIT_INTERFACE(&desc);
    desc.type = SDL_JOYSTICK_TYPE_GAMEPAD;
    desc.naxes = SDL_GAMEPAD_AXIS_COUNT;
    desc.nbuttons = SDL_GAMEPAD_BUTTON_COUNT;
    desc.name = "stok virtual test pad";
    const SDL_JoystickID id = SDL_AttachVirtualJoystick(&desc);
    if (id == 0) {
        MESSAGE("virtual joysticks are not available here (" << SDL_GetError() << "): the gamepad path was skipped");
        return;
    }
    Window::pollEvents(&input); // SDL announces the new gamepad
    if (!input.gamepadConnected(0)) {
        SDL_DetachVirtualJoystick(id);
        MESSAGE("the virtual joystick did not appear as a gamepad: the gamepad path was skipped");
        return;
    }
    CHECK(input.connectedGamepads() == 1);

    SDL_Joystick *joystick = SDL_OpenJoystick(id);
    REQUIRE(joystick != nullptr);
    CHECK(SDL_SetJoystickVirtualAxis(joystick, SDL_GAMEPAD_AXIS_LEFTX, 16384)); // right, about half
    CHECK(SDL_SetJoystickVirtualAxis(joystick, SDL_GAMEPAD_AXIS_LEFTY, -32768)); // SDL: negative is UP
    CHECK(SDL_SetJoystickVirtualAxis(joystick, SDL_GAMEPAD_AXIS_LEFT_TRIGGER, 32767));
    CHECK(SDL_SetJoystickVirtualButton(joystick, SDL_GAMEPAD_BUTTON_SOUTH, true));
    SDL_UpdateJoysticks();
    Window::pollEvents(&input);

    CHECK(input.rawAxis(0, GamepadAxis::LeftX) == doctest::Approx(0.5f).epsilon(0.01));
    CHECK(input.rawAxis(0, GamepadAxis::LeftY) == doctest::Approx(1.0f).epsilon(0.001)); // flipped: up is positive
    CHECK(input.rawAxis(0, GamepadAxis::LeftTrigger) == doctest::Approx(1.0f).epsilon(0.001));
    CHECK(input.down(0, GamepadButton::South));
    CHECK(input.pressed(0, GamepadButton::South));

    CHECK(SDL_SetJoystickVirtualButton(joystick, SDL_GAMEPAD_BUTTON_SOUTH, false));
    SDL_UpdateJoysticks();
    input.endFrame();
    Window::pollEvents(&input);
    CHECK_FALSE(input.down(0, GamepadButton::South));
    CHECK(input.released(0, GamepadButton::South));

    SDL_CloseJoystick(joystick);
    SDL_DetachVirtualJoystick(id);
    SDL_UpdateJoysticks();
    Window::pollEvents(&input);
    CHECK_FALSE(input.gamepadConnected(0)); // unplugged
}
