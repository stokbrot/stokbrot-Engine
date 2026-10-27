#pragma once

#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <vector>

namespace stok::editor {

struct CommandLine {
    bool help = false;
    bool headless =
        false; // SDL dummy video driver, offscreen rendering only (tests); no window appears
    std::optional<int64_t>
        frames;       // run exactly this many frames; unset = until the window is closed
    int width = 1600; // window size in window units (headless: the size of the picture)
    int height = 900;
    std::optional<std::filesystem::path>
        screenshot; // the last frame as PNG (needs the GPU, also headless)
    std::optional<std::filesystem::path> stats;
    std::optional<std::filesystem::path>
        project; // a .stokproj file or a folder containing one: opens the workspace instead of the
                 // project browser
    std::optional<std::filesystem::path>
        userDir; // the real folder behind user:// (default: %APPDATA%/Stokbrot/editor)
    std::optional<std::filesystem::path>
        inputScript; // Task 6.2: scripted input (stok/platform/input_script.hpp) replaces the real
                     // devices
    bool perfPanel = false;   // --perf-panel: open the Performance panel at startup (Task 10.0)
    bool waitForCook = false; // --wait-for-cook: after --frames, keep running until the background
                              // cook has finished (tests, Editor round 1)
    // Tests (Editor round 1): what a person would click, at a frame. The close and the cancel go through
    // the same code as the menu and the button.
    // --test-do FRAME:ACTION[:ARG] (repeatable): what a person would click, at a frame (new_scene,
    // open_scene:FILE, save_as:FILE, save, answer_save, answer_discard, answer_cancel, close,
    // add_cube, add_plane, duplicate, delete, select:NAME, play, stop, play_in_player)
    struct TestAction {
        int64_t frame = 0;
        std::string action;
        std::string arg;
    };
    std::vector<TestAction> testActions;
    std::optional<int64_t>
        testCloseProjectFrame; // --test-close-project-frame N: File > Close Project at frame N
    std::optional<std::filesystem::path>
        testSwitchProject; // --test-switch-project PATH: with the above, open this project at that
                           // frame instead
    std::optional<int64_t> testCancelCookFrame; // --test-cancel-cook-frame N: the Cancel button of
                                                // the Assets panel at frame N
    bool resetLayout = false; // ignore the saved window layout and build the default one

    // Task 6.1: no window, no GPU: do one job and exit
    bool listTemplates = false; // --list-templates: id, name and description of every template
    std::optional<std::string> newProject; // --new-project NAME: create <dir>/NAME from --template
                                           // and print the .stokproj path
    std::string templateId = "default";    // --template ID (empty and game_code are old names of default)
    std::optional<std::filesystem::path>
        directory; // --dir PATH: where the project folder goes (default: the current folder)
    std::optional<std::filesystem::path>
        templatesDir; // --templates-dir PATH (default: templates/ next to the executable)
};

struct ParseResult {
    CommandLine options;
    std::string error; // empty on success
};

ParseResult parseCommandLine(int argc, const char *const *argv);

const char *usageText();

} // namespace stok::editor
