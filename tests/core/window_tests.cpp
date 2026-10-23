#include "stok/platform/window.hpp"

#include <SDL3/SDL.h>
#include <doctest/doctest.h>

#include <memory>
#include <string>
#include <vector>

namespace {

using stok::Window;
using stok::WindowConfig;

std::unique_ptr<Window> makeWindow(int width = 640, int height = 480, const char *title = "stok test window") {
    std::string error;
    auto window = Window::create({.title = title, .width = width, .height = height, .headless = true}, &error);
    REQUIRE_MESSAGE(window != nullptr, error);
    return window;
}

// Sends a window event to `window`, as the operating system would.
void push(const Window &window, SDL_EventType type) {
    SDL_Event event{};
    event.type = type;
    event.window.windowID = window.id();
    REQUIRE(SDL_PushEvent(&event));
}

bool videoIsRunning() { return SDL_WasInit(SDL_INIT_VIDEO) != 0; }

} // namespace

TEST_CASE("Window: a headless window uses the dummy driver and reports its size") {
    auto window = makeWindow(640, 480, "my title");
    CHECK(window->videoDriver() == "dummy");
    CHECK(window->sdlWindow() != nullptr);
    CHECK(std::string(SDL_GetWindowTitle(window->sdlWindow())) == "my title");

    const auto &state = window->state();
    CHECK(state.width == 640);
    CHECK(state.height == 480);
    CHECK(state.pixelWidth >= 640); // equal here; larger on a high-DPI display
    CHECK(state.pixelHeight >= 480);
    CHECK_FALSE(state.minimized);
    CHECK(state.focused);
    CHECK_FALSE(state.closeRequested);
    CHECK_FALSE(state.resized);

    Window::pollEvents(); // the creation events (shown, focus, size) change nothing observable
    CHECK(state.width == 640);
    CHECK_FALSE(state.minimized);
    CHECK(state.focused);
    CHECK_FALSE(state.closeRequested);
    CHECK_FALSE(state.resized); // the size event sent at creation is not a resize
}

TEST_CASE("Window: an impossible size is an error with a reason, and nothing is left running") {
    std::string error;
    CHECK(Window::create({.width = 0, .height = 100, .headless = true}, &error) == nullptr);
    CHECK(error.find("0x100") != std::string::npos);
    CHECK(error.find("at least 1x1") != std::string::npos);
    CHECK(Window::create({.width = 100, .height = -5, .headless = true}, &error) == nullptr);
    CHECK(error.find("100x-5") != std::string::npos);
    CHECK(Window::create({.width = 10, .height = 10, .headless = true}, nullptr) != nullptr); // error pointer is optional
    CHECK_FALSE(videoIsRunning()); // the failed attempts did not leak an SDL init
}

TEST_CASE("Window: resizing is reported once, with the new size") {
    auto window = makeWindow();
    Window::pollEvents();
    CHECK_FALSE(window->state().resized);

    SDL_SetWindowSize(window->sdlWindow(), 800, 600);
    SDL_SyncWindow(window->sdlWindow());
    Window::pollEvents();
    CHECK(window->state().resized);
    CHECK(window->state().width == 800);
    CHECK(window->state().height == 600);
    CHECK(window->state().pixelWidth >= 800);

    Window::pollEvents(); // nothing happened since: the flag is per poll, the size stays
    CHECK_FALSE(window->state().resized);
    CHECK(window->state().width == 800);

    SDL_SetWindowSize(window->sdlWindow(), 1000, 300); // a window can be resized again and again
    SDL_SyncWindow(window->sdlWindow());
    Window::pollEvents();
    CHECK(window->state().resized);
    CHECK(window->state().width == 1000);
    CHECK(window->state().height == 300);
}

TEST_CASE("Window: minimize, restore and maximize update the state") {
    auto window = makeWindow();
    push(*window, SDL_EVENT_WINDOW_MINIMIZED);
    Window::pollEvents();
    CHECK(window->state().minimized);

    Window::pollEvents(); // it stays minimized until told otherwise
    CHECK(window->state().minimized);

    push(*window, SDL_EVENT_WINDOW_RESTORED);
    Window::pollEvents();
    CHECK_FALSE(window->state().minimized);

    push(*window, SDL_EVENT_WINDOW_MINIMIZED);
    push(*window, SDL_EVENT_WINDOW_MAXIMIZED); // maximized implies not minimized; the last event wins
    Window::pollEvents();
    CHECK_FALSE(window->state().minimized);

    push(*window, SDL_EVENT_WINDOW_RESTORED);
    push(*window, SDL_EVENT_WINDOW_MINIMIZED); // several events in one poll are applied in order
    Window::pollEvents();
    CHECK(window->state().minimized);
}

TEST_CASE("Window: focus changes update the state") {
    auto window = makeWindow();
    CHECK(window->state().focused);
    push(*window, SDL_EVENT_WINDOW_FOCUS_LOST);
    Window::pollEvents();
    CHECK_FALSE(window->state().focused);
    push(*window, SDL_EVENT_WINDOW_FOCUS_GAINED);
    Window::pollEvents();
    CHECK(window->state().focused);
}

TEST_CASE("Window: a close request or a quit sets closeRequested for good") {
    {
        auto window = makeWindow();
        push(*window, SDL_EVENT_WINDOW_CLOSE_REQUESTED);
        Window::pollEvents();
        CHECK(window->state().closeRequested);
        Window::pollEvents();
        CHECK(window->state().closeRequested); // it does not reset
    }
    {
        auto window = makeWindow();
        SDL_Event quit{};
        quit.type = SDL_EVENT_QUIT;
        REQUIRE(SDL_PushEvent(&quit));
        Window::pollEvents();
        CHECK(window->state().closeRequested);
    }
    {
        auto window = makeWindow();
        CHECK_FALSE(window->state().closeRequested);
        window->requestClose(); // the application can ask itself to close
        CHECK(window->state().closeRequested);
    }
}

TEST_CASE("Window: with two windows, events reach only the window they are meant for") {
    auto a = makeWindow(300, 200, "a");
    auto b = makeWindow(500, 400, "b");
    CHECK(a->id() != b->id());
    Window::pollEvents(); // creating b took the focus from a: let those events settle first
    const bool aFocusedBefore = a->state().focused;
    CHECK(b->state().focused);

    push(*a, SDL_EVENT_WINDOW_MINIMIZED);
    push(*b, SDL_EVENT_WINDOW_FOCUS_LOST);
    Window::pollEvents(); // ONE pump serves both: neither window may steal the other's events
    CHECK(a->state().minimized);
    CHECK(a->state().focused == aFocusedBefore); // the focus event was not meant for a
    CHECK_FALSE(b->state().minimized);           // and the minimize was not meant for b
    CHECK_FALSE(b->state().focused);

    SDL_SetWindowSize(b->sdlWindow(), 700, 500);
    SDL_SyncWindow(b->sdlWindow());
    Window::pollEvents();
    CHECK(b->state().resized);
    CHECK(b->state().width == 700);
    CHECK_FALSE(a->state().resized);
    CHECK(a->state().width == 300);

    push(*a, SDL_EVENT_WINDOW_CLOSE_REQUESTED);
    Window::pollEvents();
    CHECK(a->state().closeRequested);
    CHECK_FALSE(b->state().closeRequested);

    SDL_Event quit{};
    quit.type = SDL_EVENT_QUIT; // a quit is for the whole application
    REQUIRE(SDL_PushEvent(&quit));
    Window::pollEvents();
    CHECK(b->state().closeRequested);
}

TEST_CASE("Window: events for windows that no longer exist, and other event types, are ignored") {
    auto window = makeWindow();
    SDL_Event stray{};
    stray.type = SDL_EVENT_WINDOW_MINIMIZED;
    stray.window.windowID = window->id() + 1000; // no such window
    REQUIRE(SDL_PushEvent(&stray));
    SDL_Event key{};
    key.type = SDL_EVENT_KEY_DOWN;
    REQUIRE(SDL_PushEvent(&key));
    SDL_Event mouse{};
    mouse.type = SDL_EVENT_MOUSE_MOTION;
    REQUIRE(SDL_PushEvent(&mouse));
    Window::pollEvents();
    CHECK_FALSE(window->state().minimized);
    CHECK_FALSE(window->state().closeRequested);
    CHECK(window->state().focused);
}

TEST_CASE("Window: pumping events with no window at all is harmless") {
    Window::pollEvents();
    Window::pollEvents();
    { auto window = makeWindow(); }
    Window::pollEvents(); // the window is gone; its pending events must not touch it
}

TEST_CASE("Window: SDL video starts with the first window and stops with the last (reference counted)") {
    CHECK_FALSE(videoIsRunning());
    {
        auto first = makeWindow();
        CHECK(videoIsRunning());
        {
            auto second = makeWindow();
            CHECK(videoIsRunning());
        }
        CHECK(videoIsRunning()); // the first one is still alive
    }
    CHECK_FALSE(videoIsRunning());

    // Every cycle restarts the SDL gamepad subsystem, which enumerates input devices (~120 ms each on Windows).
    for (int i = 0; i < 3; ++i) { // creating and destroying again leaks nothing
        auto window = makeWindow(64 + i, 64 + i);
        CHECK(window->state().width == 64 + i);
    }
    CHECK_FALSE(videoIsRunning());
}

TEST_CASE("Window: creating and destroying a window many times leaks nothing (slow)" * doctest::test_suite("slow")) {
    for (int i = 0; i < 25; ++i) {
        auto window = makeWindow(64 + i, 64 + i);
        CHECK(window->state().width == 64 + i);
    }
    CHECK_FALSE(videoIsRunning());
}

TEST_CASE("Window: the title can be changed") {
    auto window = makeWindow();
    window->setTitle("renamed");
    CHECK(std::string(SDL_GetWindowTitle(window->sdlWindow())) == "renamed");
}

TEST_CASE("Window: a headless window cannot be created while SDL already runs another video driver") {
    // start SDL video with the 'offscreen' driver (also display-free), as another part of a program might
    SDL_SetHint(SDL_HINT_VIDEO_DRIVER, "offscreen");
    REQUIRE(SDL_InitSubSystem(SDL_INIT_VIDEO));
    REQUIRE(std::string(SDL_GetCurrentVideoDriver()) == "offscreen");

    std::string error;
    CHECK(Window::create({.headless = true}, &error) == nullptr);
    CHECK(error.find("already running with the 'offscreen' driver") != std::string::npos);
    CHECK(videoIsRunning()); // the failed attempt must not have shut the other user's video down

    SDL_QuitSubSystem(SDL_INIT_VIDEO);
    SDL_ResetHint(SDL_HINT_VIDEO_DRIVER);
    CHECK_FALSE(videoIsRunning());
}

TEST_CASE("Window: display mode names round trip and an unknown name is refused") {
    for (const stok::DisplayMode mode : {stok::DisplayMode::Windowed, stok::DisplayMode::Borderless, stok::DisplayMode::Fullscreen}) {
        stok::DisplayMode back = stok::DisplayMode::Windowed;
        CHECK(stok::displayModeFromName(stok::displayModeName(mode), &back));
        CHECK(back == mode);
    }
    stok::DisplayMode untouched = stok::DisplayMode::Borderless;
    CHECK_FALSE(stok::displayModeFromName("maximized", &untouched));
    CHECK(untouched == stok::DisplayMode::Borderless);
}

TEST_CASE("Window: setSize resizes a windowed window and the new size is reported") {
    auto window = makeWindow();
    CHECK(window->displayMode() == stok::DisplayMode::Windowed);
    CHECK(window->setSize(900, 500));
    Window::pollEvents();
    CHECK(window->state().width == 900);
    CHECK(window->state().height == 500);
    CHECK(window->setSize(0, 500)); // a size below 1 is clamped to 1
    Window::pollEvents();
    CHECK(window->state().width == 1);
    CHECK(window->state().height == 500);
}

TEST_CASE("Window: the display mode can be changed and changed back") {
    auto window = makeWindow();
    window->setDisplayMode(stok::DisplayMode::Borderless);
    CHECK(window->displayMode() == stok::DisplayMode::Borderless);
    window->setDisplayMode(stok::DisplayMode::Windowed);
    CHECK(window->displayMode() == stok::DisplayMode::Windowed);
}
