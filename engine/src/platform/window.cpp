#include "stok/platform/window.hpp"

#include "sdl_input.hpp"
#include "stok/core/cvar.hpp"
#include "stok/core/log.hpp"
#include "stok/core/profile.hpp"
#include "stok/platform/input.hpp"

#include <SDL3/SDL.h>

#include <algorithm>
#include <vector>

STOK_DEFINE_LOG_CATEGORY(Platform, "platform")

namespace stok {

namespace {

// Every live window, so one pump of the (single, global) SDL event queue reaches all of them.
std::vector<Window *> &liveWindows() {
    static std::vector<Window *> windows;
    return windows;
}

} // namespace

std::unique_ptr<Window> Window::create(const WindowConfig &config, std::string *error) {
    auto fail = [&](const std::string &message) -> std::unique_ptr<Window> {
        if (error) {
            *error = message;
        }
        return nullptr;
    };
    if (config.width < 1 || config.height < 1) {
        return fail("cannot create a window of " + std::to_string(config.width) + "x" + std::to_string(config.height) +
                    ": the size must be at least 1x1");
    }

    if (config.vulkan && config.headless) { // refused before the dummy driver hint is set, which would stick for the process
        return fail("cannot create a Vulkan window in headless mode: the dummy video driver has no surfaces");
    }
    if (config.headless) {
        SDL_SetHint(SDL_HINT_VIDEO_DRIVER, "dummy"); // only takes effect when the video subsystem starts
    }
    if (!SDL_InitSubSystem(SDL_INIT_VIDEO)) { // reference counted: one call per window
        return fail(std::string("cannot start SDL video: ") + SDL_GetError());
    }
    const std::string driver = SDL_GetCurrentVideoDriver() ? SDL_GetCurrentVideoDriver() : "";
    if (config.headless && driver != "dummy") {
        SDL_QuitSubSystem(SDL_INIT_VIDEO);
        return fail("cannot create a headless window: SDL video is already running with the '" + driver + "' driver");
    }

    SDL_WindowFlags flags = SDL_WINDOW_HIGH_PIXEL_DENSITY;
    if (config.resizable) {
        flags |= SDL_WINDOW_RESIZABLE;
    }
    if (config.vulkan) {
        flags |= SDL_WINDOW_VULKAN;
    }
    if (config.hidden) {
        flags |= SDL_WINDOW_HIDDEN;
    }
    SDL_Window *handle = SDL_CreateWindow(config.title.c_str(), config.width, config.height, flags);
    if (!handle) {
        const std::string reason = SDL_GetError();
        SDL_QuitSubSystem(SDL_INIT_VIDEO);
        return fail("cannot create the window: " + reason);
    }

    std::unique_ptr<Window> window(new Window());
    window->window_ = handle;
    window->id_ = SDL_GetWindowID(handle);
    window->videoDriver_ = driver;
    const SDL_WindowFlags actual = SDL_GetWindowFlags(handle);
    window->state_.minimized = (actual & SDL_WINDOW_MINIMIZED) != 0;
    window->state_.focused = (actual & SDL_WINDOW_INPUT_FOCUS) != 0;
    window->refreshSize();
    if (config.textInput && !SDL_StartTextInput(handle)) {
        STOK_LOG_WARN(Platform, "text input is unavailable: {}", SDL_GetError());
    }
    // Gamepads are optional: a machine without a joystick subsystem still gets a window.
    {
        STOK_PROFILE_ZONE("SDL gamepad init"); // enumerates input devices: ~110 ms on Windows
        window->gamepadSubsystem_ = SDL_InitSubSystem(SDL_INIT_GAMEPAD);
    }
    if (!window->gamepadSubsystem_) {
        STOK_LOG_WARN(Platform, "gamepads are unavailable: {}", SDL_GetError());
    }
    liveWindows().push_back(window.get());

    STOK_LOG_INFO(Platform, "window '{}' created: {}x{} ({}x{} pixels), video driver '{}'", config.title,
                  window->state_.width, window->state_.height, window->state_.pixelWidth, window->state_.pixelHeight,
                  driver);
    return window;
}

Window::~Window() {
    auto &windows = liveWindows();
    windows.erase(std::remove(windows.begin(), windows.end(), this), windows.end());
    if (windows.empty()) {
        detail::closeAllGamepads(); // before SDL shuts the gamepad subsystem down
    }
    if (window_) {
        SDL_DestroyWindow(window_);
        if (gamepadSubsystem_) {
            SDL_QuitSubSystem(SDL_INIT_GAMEPAD);
        }
        SDL_QuitSubSystem(SDL_INIT_VIDEO);
    }
}

bool Window::setRelativeMouseMode(bool enabled) {
    if (!SDL_SetWindowRelativeMouseMode(window_, enabled)) {
        STOK_LOG_WARN(Platform, "relative mouse mode {} failed on the '{}' video driver: {}", enabled ? "on" : "off",
                      videoDriver_, SDL_GetError());
        return false;
    }
    return true;
}

bool Window::relativeMouseMode() const { return SDL_GetWindowRelativeMouseMode(window_); }

void Window::setTitle(const std::string &title) { SDL_SetWindowTitle(window_, title.c_str()); }

void Window::show() { SDL_ShowWindow(window_); }

const char *displayModeName(DisplayMode mode) {
    switch (mode) {
    case DisplayMode::Windowed: return "windowed";
    case DisplayMode::Borderless: return "borderless";
    case DisplayMode::Fullscreen: return "fullscreen";
    }
    return "windowed";
}

bool displayModeFromName(std::string_view name, DisplayMode *out) {
    for (const DisplayMode mode : {DisplayMode::Windowed, DisplayMode::Borderless, DisplayMode::Fullscreen}) {
        if (name == displayModeName(mode)) {
            if (out != nullptr) {
                *out = mode;
            }
            return true;
        }
    }
    return false;
}

void registerWindowCVars(CVarRegistry &registry) {
    if (registry.exists("window.display_mode")) {
        return;
    }
    registry.add<std::string>("window.display_mode", "windowed", "Window mode: windowed, borderless (desktop resolution) or fullscreen (exclusive, nearest to window.width x window.height) (Task 9.6)",
                              CVAR_SAVED, [](const CVarValue &value) -> std::string {
                                  return displayModeFromName(std::get<std::string>(value), nullptr) ? std::string() : "must be windowed, borderless or fullscreen";
                              });
    const auto range = [](const CVarValue &value) -> std::string {
        const int64_t v = std::get<int64_t>(value);
        return (v >= 320 && v <= 16384) ? std::string() : "must be between 320 and 16384";
    };
    registry.add<int64_t>("window.width", 1280, "Width of the window in pixels (windowed) or the resolution asked of the exclusive mode (Task 9.6)", CVAR_SAVED, range);
    registry.add<int64_t>("window.height", 720, "Height of the window in pixels (windowed) or the resolution asked of the exclusive mode (Task 9.6)", CVAR_SAVED, range);
}

bool Window::setSize(int width, int height) {
    STOK_PROFILE_ZONE("Window::setSize");
    width = std::max(width, 1);
    height = std::max(height, 1);
    requestedWidth_ = width;
    requestedHeight_ = height;
    if (displayMode_ == DisplayMode::Borderless) {
        return true; // the desktop resolution rules; the size applies when the window is windowed again
    }
    if (displayMode_ == DisplayMode::Fullscreen) {
        return setDisplayMode(DisplayMode::Fullscreen); // picks the mode for the new size
    }
    if (!SDL_SetWindowSize(window_, width, height)) {
        STOK_LOG_WARN(Platform, "cannot set the window size to {}x{}: {}", width, height, SDL_GetError());
        return false;
    }
    SDL_SyncWindow(window_);
    refreshSize();
    state_.resized = true;
    return true;
}

bool Window::setDisplayMode(DisplayMode mode) {
    STOK_PROFILE_ZONE("Window::setDisplayMode");
    bool ok = true;
    if (mode == DisplayMode::Windowed) {
        ok = SDL_SetWindowFullscreen(window_, false);
    } else if (mode == DisplayMode::Borderless) {
        ok = SDL_SetWindowFullscreenMode(window_, nullptr) && SDL_SetWindowFullscreen(window_, true); // nullptr = the desktop mode
    } else {
        const SDL_DisplayID display = SDL_GetDisplayForWindow(window_);
        SDL_DisplayMode best{};
        const int width = requestedWidth_ > 0 ? requestedWidth_ : state_.width;
        const int height = requestedHeight_ > 0 ? requestedHeight_ : state_.height;
        ok = SDL_GetClosestFullscreenDisplayMode(display, width, height, 0.0f, true, &best) && SDL_SetWindowFullscreenMode(window_, &best) &&
             SDL_SetWindowFullscreen(window_, true);
    }
    if (!ok) {
        STOK_LOG_WARN(Platform, "cannot switch to display mode {}: {}", displayModeName(mode), SDL_GetError());
        return false;
    }
    SDL_SyncWindow(window_);
    displayMode_ = mode;
    if (mode == DisplayMode::Windowed && requestedWidth_ > 0) {
        SDL_SetWindowSize(window_, requestedWidth_, requestedHeight_);
        SDL_SyncWindow(window_);
    }
    refreshSize();
    state_.resized = true;
    return true;
}

void Window::refreshSize() {
    SDL_GetWindowSize(window_, &state_.width, &state_.height);
    SDL_GetWindowSizeInPixels(window_, &state_.pixelWidth, &state_.pixelHeight);
}

void Window::handleWindowEvent(uint32_t eventType) {
    switch (eventType) {
    case SDL_EVENT_WINDOW_CLOSE_REQUESTED:
        state_.closeRequested = true;
        break;
    case SDL_EVENT_WINDOW_RESIZED:
    case SDL_EVENT_WINDOW_PIXEL_SIZE_CHANGED: {
        const WindowState before = state_;
        refreshSize(); // ask SDL for the real size: the event only carries one of the two
        // creating a window also sends a size event; only a real change counts as "resized"
        if (state_.width != before.width || state_.height != before.height || state_.pixelWidth != before.pixelWidth ||
            state_.pixelHeight != before.pixelHeight) {
            state_.resized = true;
        }
        break;
    }
    case SDL_EVENT_WINDOW_MINIMIZED:
        state_.minimized = true;
        break;
    case SDL_EVENT_WINDOW_RESTORED:
    case SDL_EVENT_WINDOW_MAXIMIZED: // a maximized window is by definition not minimized
        state_.minimized = false;
        break;
    case SDL_EVENT_WINDOW_FOCUS_GAINED:
        state_.focused = true;
        break;
    case SDL_EVENT_WINDOW_FOCUS_LOST:
        state_.focused = false;
        break;
    default:
        break;
    }
}

void Window::pollEvents(InputState *input) {
    STOK_PROFILE_ZONE("Window::pollEvents");
    auto &windows = liveWindows();
    for (Window *window : windows) {
        window->state_.resized = false; // "resized" means: since the previous pump
    }
    SDL_Event event;
    while (SDL_PollEvent(&event)) {
        if (event.type == SDL_EVENT_QUIT) {
            for (Window *window : windows) {
                window->state_.closeRequested = true;
            }
        } else if (event.type >= SDL_EVENT_WINDOW_FIRST && event.type <= SDL_EVENT_WINDOW_LAST) {
            for (Window *window : windows) {
                if (window->id_ == event.window.windowID) {
                    window->handleWindowEvent(event.type);
                    break;
                }
            }
            if (input && event.type == SDL_EVENT_WINDOW_FOCUS_LOST) {
                InputEvent lost;
                lost.type = InputEventType::FocusLost; // a key released while another window had the focus would stay "down" forever
                input->apply(lost);
            }
        } else if (event.type == SDL_EVENT_TEXT_INPUT) {
            if (input) { // typed characters are not an InputEvent: they carry text, and only text fields want them
                input->appendText(event.text.text);
            }
        } else if (input) {
            InputEvent translated;
            if (detail::translateSdlEvent(event, translated)) {
                input->apply(translated);
            }
        } else {
            // not interested in input, but a gamepad that is plugged in must still be opened and closed
            InputEvent ignored;
            detail::translateSdlEvent(event, ignored);
        }
    }
}

} // namespace stok
