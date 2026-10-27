#pragma once

#include "stok/core/export.hpp"

#include <cstdint>
#include <memory>
#include <string>
#include <string_view>

// An OS window on SDL3. SDL itself stays out of this header (only the handle type is forward
// declared).
//
//   auto window = stok::Window::create({.title = "Game", .width = 1280, .height = 720}, &error);
//   each frame:  stok::Window::pollEvents();           // once per frame, pumps ALL windows
//                if (window->state().closeRequested) break;
//                if (window->state().minimized) { sleep; continue; }
//
// Headless mode (`headless = true`) uses SDL's "dummy" video driver: the same code path runs with
// no display, which is how tests and the player's `--headless` work. The dummy driver ignores
// requests to minimize or move a window, so minimize/restore/focus can only be exercised there with
// events. Window state is driven by events, not by polling flags, so it behaves the same on every
// driver. Not thread-safe: create windows and poll events on the main thread.

struct SDL_Window;

namespace stok {

class InputState;

struct WindowConfig {
    std::string title = "Stokbrot";
    int width = 1280; // in window units; must be at least 1
    int height = 720;
    bool resizable = true;
    bool headless = false; // use the dummy video driver: no display needed
    bool vulkan = false; // the window can be presented to with Vulkan (SDL_WINDOW_VULKAN); not with
                         // `headless`
    bool hidden = false; // created without being shown (tests that need a real surface but must not
                         // pop up a window)
    bool textInput = false; // Task 6.1: deliver typed characters (InputState::textInput), for text
                            // fields; a game that only reads keys leaves it off
};

// Task 9.6: Windowed = a normal window of setSize(); Borderless = fullscreen at the desktop
// resolution (no mode switch); Fullscreen = exclusive, the display mode nearest to setSize()
// (width, height). The names are those of the cvar window.display_mode.
enum class DisplayMode : uint8_t { Windowed, Borderless, Fullscreen };
STOK_API const char *displayModeName(DisplayMode mode); // "windowed", "borderless", "fullscreen"
STOK_API bool displayModeFromName(std::string_view name, DisplayMode *out);

class CVarRegistry;
// window.display_mode ("windowed"/"borderless"/"fullscreen"), window.width, window.height (all
// saved): what the player creates its window with and applies while it runs. Once; a second call
// does nothing.
STOK_API void registerWindowCVars(CVarRegistry &registry);

struct WindowState {
    int width = 0; // window units
    int height = 0;
    int pixelWidth = 0; // framebuffer pixels (larger than the window on high-DPI displays)
    int pixelHeight = 0;
    bool minimized = false;
    bool focused = false;
    bool closeRequested =
        false;            // the user closed the window, or the application is quitting; stays set
    bool resized = false; // the size changed during the most recent pollEvents()
};

class STOK_API Window {
public:
    // Returns nullptr and fills `error` (with SDL's reason) if the window cannot be created.
    static std::unique_ptr<Window> create(const WindowConfig &config, std::string *error);
    ~Window();
    Window(const Window &) = delete;
    Window &operator=(const Window &) = delete;

    // Pumps the operating system's event queue once and updates the state of every window.
    // Keyboard, mouse and gamepad events are applied to `input` (see stok/platform/input.hpp); pass
    // nullptr to ignore them, as a scripted run does. Losing the focus of any window releases
    // everything that is held in `input`.
    static void pollEvents(InputState *input = nullptr);

    // Relative mouse mode hides and captures the pointer and delivers raw motion
    // (InputState::mouseDeltaX/Y), WITHOUT the operating system's pointer acceleration (SDL scales
    // relative motion by the system curve only if SDL_MOUSE_RELATIVE_SYSTEM_SCALE is set; it is
    // not). Returns false if the driver refuses (the dummy driver of a headless window may), and
    // then relativeMouseMode() stays false.
    bool setRelativeMouseMode(bool enabled);
    bool relativeMouseMode() const;

    const WindowState &state() const { return state_; }
    void requestClose() { state_.closeRequested = true; }
    // Task 13.1: the program decided not to close (an editor asking about unsaved changes); the
    // next close request sets it again.
    void cancelClose() { state_.closeRequested = false; }
    void setTitle(const std::string &title);
    void show(); // shows a window created hidden (the player does it after the first frame)
    // The size of the window (in windowed mode) or the resolution asked of an exclusive mode; false
    // if the driver refuses (the dummy driver of a headless window accepts and reports the new
    // size). The next pollEvents() reports the change in state().resized.
    bool setSize(int width, int height);
    // Switches the display mode; false if the driver refuses (the previous mode stays).
    bool setDisplayMode(DisplayMode mode);
    DisplayMode displayMode() const { return displayMode_; }
    const std::string &videoDriver() const { return videoDriver_; } // "windows", "dummy", ...
    uint32_t id() const { return id_; }
    SDL_Window *sdlWindow() const {
        return window_;
    } // the GPU device creates its Vulkan surface from this (Task 2.5)

private:
    Window() = default;
    void handleWindowEvent(uint32_t eventType);
    void refreshSize();

    SDL_Window *window_ = nullptr;
    uint32_t id_ = 0;
    WindowState state_;
    std::string videoDriver_;
    DisplayMode displayMode_ = DisplayMode::Windowed;
    int requestedWidth_ = 0, requestedHeight_ = 0; // the last setSize(), for the exclusive mode
    bool gamepadSubsystem_ = false; // this window holds a reference to SDL's gamepad subsystem
};

} // namespace stok
