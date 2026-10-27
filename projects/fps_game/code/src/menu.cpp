#include "fps_game/level.hpp"
#include "stok/game/gameplay.hpp"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <vector>

// The menus (Task 9.6): main menu, pause menu, settings and the end screen. The engine surface used
// is the gameplay façade only (ui*, setting, setSetting, saveSettings, setMenuOpen, beginRebind,
// quitGame, actions). The documents are project://ui/*.rml; a button carries data-event="name", the
// settings rows carry "dec:<cvar>", "inc:<cvar>", "cycle:<cvar>" and "rebind:<Action>".

namespace fps_game {

namespace {

namespace game = stok::game;

enum class Screen { None, Main, Pause, Settings, End, Dead };

struct State {
    Screen screen = Screen::None;
    Screen settingsFrom = Screen::Main; // where Back goes
    std::string rebindTarget;           // the action whose binding the menu waits for
};
State g_state;

struct Slider {
    const char *cvar;
    double step, low, high;
    double display; // shown value = cvar * display
    const char *format;
};
const Slider SLIDERS[] = {
    {"input.mouse_sensitivity", 0.1, 0.1, 5.0, 1.0, "%.1f"},
    {"camera.fov", 5.0, 50.0, 110.0, 1.0, "%.0f"},
    {"audio.volume.master", 0.1, 0.0, 1.0, 100.0, "%.0f%%"},
    {"audio.volume.music", 0.1, 0.0, 1.0, 100.0, "%.0f%%"},
    {"audio.volume.sfx", 0.1, 0.0, 1.0, 100.0, "%.0f%%"},
    {"audio.volume.ui", 0.1, 0.0, 1.0, 100.0, "%.0f%%"},
    {"render.scale", 0.05, 0.5, 1.0, 100.0, "%.0f%%"}, // Task 11.11
};

struct Choice {
    const char
        *cvar; // "window.resolution" is no cvar: it sets window.width and window.height together
    std::vector<const char *> values;
    std::vector<const char *> labels;
};
const std::vector<Choice> &choices() {
    static const std::vector<Choice> list = {
        {"input.invert_y", {"false", "true"}, {"Off", "On"}},
        {"window.display_mode",
         {"windowed", "borderless", "fullscreen"},
         {"Windowed", "Borderless", "Fullscreen"}},
        {"window.resolution",
         {"1280x720", "1600x900", "1920x1080", "2560x1440"},
         {"1280 x 720", "1600 x 900", "1920 x 1080", "2560 x 1440"}},
        {"gpu.present_mode", {"fifo", "mailbox", "immediate"}, {"On", "Triple buffer", "Off"}},
        // Task 11.11: graphics. render.quality is a backend special: picking a level sets its whole
        // column of cvars, "custom" (shown only) means single cvars deviate
        {"render.quality", {"low", "medium", "high", "ultra"}, {"Low", "Medium", "High", "Ultra"}},
        {"render.taa", {"false", "true"}, {"Off", "On"}},
        {"render.gtao", {"false", "true"}, {"Off", "On"}},
        {"render.ssr", {"false", "true"}, {"Off", "On"}},
        {"render.fog", {"false", "true"}, {"Off", "On"}},
    };
    return list;
}

const char *const ACTIONS[] = {"Jump", "Crouch", "Run", "Fire", "Reload", "Interact"};
const char *const DOCUMENTS[] = {"main_menu", "pause", "settings", "end", "dead"};

std::string elementOf(const std::string &cvar) {
    std::string id = "v_" + cvar;
    std::replace(id.begin(), id.end(), '.', '_');
    return id;
}

std::string resolutionOf(stok::World &world) {
    return game::setting(world, "window.width") + "x" + game::setting(world, "window.height");
}

std::string currentValue(stok::World &world, const std::string &cvar) {
    return cvar == "window.resolution" ? resolutionOf(world) : game::setting(world, cvar);
}

std::string numberText(double value, const char *format) {
    char text[32];
    std::snprintf(text, sizeof text, format, value);
    return text;
}

void refreshSettings(stok::World &world) {
    for (const Slider &slider : SLIDERS) {
        const double value = std::strtod(game::setting(world, slider.cvar).c_str(), nullptr);
        game::uiSetText(world, "settings", elementOf(slider.cvar),
                        numberText(value * slider.display, slider.format));
    }
    for (const Choice &choice : choices()) {
        const std::string now = currentValue(world, choice.cvar);
        std::string label =
            now; // a value that is not in the list is shown as it is ("custom" becomes "Custom")
        if (!label.empty()) {
            label[0] = static_cast<char>(std::toupper(static_cast<unsigned char>(label[0])));
        }
        for (size_t i = 0; i < choice.values.size(); ++i) {
            if (now == choice.values[i]) {
                label = choice.labels[i];
            }
        }
        game::uiSetText(world, "settings", elementOf(choice.cvar), label);
    }
    // some graphics settings (shadow map size, anisotropy, particle pool) are read only when the
    // renderer is created
    game::uiSetText(world, "settings", "restart_note",
                    game::setting(world, "render.quality.restart") == "true"
                        ? "Restart needed for some changes"
                        : "");
    for (const char *action : ACTIONS) {
        const bool waiting = g_state.rebindTarget == action && game::rebinding(world);
        game::uiSetText(world, "settings", std::string("b_") + action,
                        waiting ? "press a key..." : game::bindingName(world, action));
    }
}

void open(stok::World &world, Screen screen) {
    for (const char *document : DOCUMENTS) {
        game::uiHide(world, document);
    }
    g_state.screen = screen;
    g_state.rebindTarget.clear();
    switch (screen) {
    case Screen::Main:
        game::uiShow(world, "main_menu");
        break;
    case Screen::Pause:
        game::uiShow(world, "pause");
        break;
    case Screen::Settings:
        refreshSettings(world);
        game::uiShow(world, "settings");
        break;
    case Screen::End:
        game::uiShow(world, "end");
        break;
    case Screen::Dead:
        game::uiShow(world, "dead");
        break;
    case Screen::None:
        break;
    }
    game::setMenuOpen(world, screen != Screen::None, true);
}

void adjust(stok::World &world, const std::string &cvar, int direction) {
    for (const Slider &slider : SLIDERS) {
        if (cvar != slider.cvar) {
            continue;
        }
        double value = std::strtod(game::setting(world, cvar).c_str(), nullptr);
        value = std::round((value + direction * slider.step) / slider.step) *
                slider.step; // no drift from repeated 0.1 steps
        value = std::clamp(value, slider.low, slider.high);
        char text[32];
        std::snprintf(text, sizeof text, "%.4g", value);
        game::setSetting(world, cvar, text);
    }
}

void cycle(stok::World &world, const std::string &cvar) {
    for (const Choice &choice : choices()) {
        if (cvar != choice.cvar) {
            continue;
        }
        const std::string now = currentValue(world, cvar);
        size_t index = 0;
        for (size_t i = 0; i < choice.values.size(); ++i) {
            if (now == choice.values[i]) {
                index = i + 1;
            }
        }
        const std::string next = choice.values[index % choice.values.size()];
        if (cvar == "window.resolution") {
            const size_t x = next.find('x');
            game::setSetting(world, "window.width", next.substr(0, x));
            game::setSetting(world, "window.height", next.substr(x + 1));
        } else {
            game::setSetting(world, cvar, next);
        }
    }
}

// Task 9.7: Continue loads the last checkpoint; a missing or refused save leaves the menu open
void continueGame(stok::World &world) {
    if (!game::loadGame(world, "checkpoint")) {
        game::uiSetText(world, "main_menu", "continue", "No usable save");
        return;
    }
    open(world, Screen::None);
    game::emit(world, "game.continue");
}

void handle(stok::World &world, const std::string &event) {
    const size_t colon = event.find(':');
    const std::string verb = event.substr(0, colon);
    const std::string argument =
        colon == std::string::npos ? std::string() : event.substr(colon + 1);
    if (verb == "start") {
        open(world, Screen::None);
        game::emit(world, "game.start");
    } else if (verb == "continue") {
        continueGame(world);
    } else if (verb == "resume") {
        open(world, Screen::None);
    } else if (verb == "restart") { // Play again: back to the state of the start of the run
        game::loadGame(world, "start");
        open(world, Screen::None);
        game::emit(world, "game.restart");
    } else if (verb == "retry") { // after dying: the last checkpoint
        game::loadGame(world, game::hasSave(world, "checkpoint") ? "checkpoint" : "start");
        open(world, Screen::None);
        game::emit(world, "game.retry");
    } else if (verb == "settings") {
        g_state.settingsFrom = g_state.screen;
        open(world, Screen::Settings);
    } else if (verb == "back") {
        game::saveSettings(world);
        open(world, g_state.settingsFrom);
    } else if (verb == "quit") {
        game::saveSettings(world);
        game::quitGame(world);
    } else if (verb == "dec" || verb == "inc") {
        adjust(world, argument, verb == "inc" ? 1 : -1);
    } else if (verb == "cycle") {
        cycle(world, argument);
    } else if (verb == "rebind") {
        g_state.rebindTarget = argument;
        game::beginRebind(world, argument);
    } else if (verb == "reset_bindings") {
        game::resetBindings(world);
    }
    if (g_state.screen == Screen::Settings) {
        refreshSettings(world);
    }
}

} // namespace

void registerMenuSystems(stok::SystemRegistrar &systems) {
    // Presentation runs every frame, also while a menu pauses the fixed ticks
    systems.add(
        stok::Stage::Presentation, "menu", [](stok::World &world, const stok::StageContext &) {
            static uint32_t seen = UINT32_MAX;
            if (game::callbacksStale(world, seen)) { // first frame and after a module reload
                g_state = State{};
                for (const char *document : DOCUMENTS) {
                    game::uiHide(world, document);
                }
                game::setMenuOpen(world, false, false);
                game::onEvent(world, "game.end",
                              [&world](game::EntityId) { open(world, Screen::End); });
                game::onEvent(world, "entity.died", [&world](game::EntityId subject) {
                    if (subject != game::NO_ENTITY && subject == game::find(world, "player")) {
                        open(world, Screen::Dead);
                    }
                });
                if (const std::string slot = game::setting(world, "game.load_slot");
                    !slot.empty()) {
                    game::loadGame(
                        world,
                        slot); // a refused file is logged by the player; the game starts fresh
                } else if (game::setting(world, "game.start_menu") == "true" ||
                           game::find(world, "main_menu_marker") != game::NO_ENTITY) {
                    open(world, Screen::Main);
                    game::uiSetText(world, "main_menu", "continue",
                                    game::hasSave(world, "checkpoint") ? "Continue"
                                                                       : "No save yet");
                }
            }
            for (const std::string &event : game::uiEvents(world)) {
                handle(world, event);
            }
            const bool waiting = game::rebinding(world);
            if (!waiting &&
                !g_state.rebindTarget.empty()) { // the key was taken (or Escape cancelled)
                g_state.rebindTarget.clear();
                refreshSettings(world);
            } else if (waiting && g_state.screen == Screen::Settings) {
                refreshSettings(world);
            }
            if (waiting) {
                return; // Escape cancelled the capture this frame, not the menu
            }
            switch (g_state.screen) {
            case Screen::None:
                if (game::actionPressed(world, "Pause")) {
                    open(world, Screen::Pause);
                }
                break;
            case Screen::Pause:
                if (game::actionPressed(world, "MenuBack")) {
                    open(world, Screen::None);
                }
                break;
            case Screen::Settings:
                if (game::actionPressed(world, "MenuBack")) {
                    game::saveSettings(world);
                    open(world, g_state.settingsFrom);
                }
                break;
            case Screen::Main:
            case Screen::End:
            case Screen::Dead:
                break;
            }
        });
}

} // namespace fps_game
