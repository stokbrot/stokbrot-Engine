#include "command_line.hpp"

#include <charconv>
#include <string_view>

namespace stok::editor {

namespace {

bool parseInt(std::string_view text, int64_t *out) {
    const char *end = text.data() + text.size();
    const auto [pointer, error] = std::from_chars(text.data(), end, *out);
    return error == std::errc() && pointer == end;
}

} // namespace

ParseResult parseCommandLine(int argc, const char *const *argv) {
    ParseResult result;
    CommandLine &options = result.options;
    for (int i = 1; i < argc; ++i) {
        const std::string_view argument = argv[i];
        auto value = [&](const char *what) -> const char * {
            if (i + 1 >= argc) {
                result.error = std::string(argument) + " needs " + what;
                return nullptr;
            }
            return argv[++i];
        };
        auto intValue = [&](int64_t minimum, int64_t maximum, int64_t *out) {
            const char *text = value("a number");
            if (text == nullptr) {
                return false;
            }
            if (!parseInt(text, out) || *out < minimum || *out > maximum) {
                result.error = std::string(argument) + ": '" + text +
                               "' is not a whole number from " + std::to_string(minimum) + " to " +
                               std::to_string(maximum);
                return false;
            }
            return true;
        };

        if (argument == "--help" || argument == "-h") {
            options.help = true;
        } else if (argument == "--headless") {
            options.headless = true;
        } else if (argument == "--perf-panel") {
            options.perfPanel = true;
        } else if (argument == "--wait-for-cook") {
            options.waitForCook = true;
        } else if (argument == "--test-close-project-frame" ||
                   argument == "--test-cancel-cook-frame") {
            int64_t frame = 0;
            if (!intValue(0, 1000000, &frame)) {
                return result;
            }
            (argument == "--test-cancel-cook-frame" ? options.testCancelCookFrame
                                                    : options.testCloseProjectFrame) = frame;
        } else if (argument == "--test-do") {
            const char *text = value("FRAME:ACTION[:ARG]");
            if (text == nullptr) {
                return result;
            }
            const std::string_view spec = text;
            const size_t first = spec.find(':');
            const size_t second =
                first == std::string_view::npos ? first : spec.find(':', first + 1);
            CommandLine::TestAction action;
            if (first == std::string_view::npos ||
                !parseInt(spec.substr(0, first), &action.frame)) {
                result.error =
                    "--test-do expects FRAME:ACTION[:ARG], got '" + std::string(spec) + "'";
                return result;
            }
            action.action = std::string(spec.substr(first + 1, second == std::string_view::npos
                                                                   ? std::string_view::npos
                                                                   : second - first - 1));
            if (second != std::string_view::npos) {
                action.arg = std::string(spec.substr(second + 1));
            }
            options.testActions.push_back(std::move(action));
        } else if (argument == "--test-switch-project") {
            const char *text = value("a path");
            if (text == nullptr) {
                return result;
            }
            options.testSwitchProject = std::filesystem::path(text);
        } else if (argument == "--reset-layout") {
            options.resetLayout = true;
        } else if (argument == "--list-templates") {
            options.listTemplates = true;
        } else if (argument == "--new-project" || argument == "--template") {
            const char *text = value("a name");
            if (text == nullptr) {
                return result;
            }
            if (argument == "--new-project") {
                options.newProject = text;
            } else {
                options.templateId = text;
            }
        } else if (argument == "--dir" || argument == "--templates-dir") {
            const char *text = value("a path");
            if (text == nullptr) {
                return result;
            }
            (argument == "--dir" ? options.directory : options.templatesDir) =
                std::filesystem::path(text);
        } else if (argument == "--frames") {
            int64_t frames = 0;
            if (!intValue(1, 1'000'000'000, &frames)) {
                return result;
            }
            options.frames = frames;
        } else if (argument == "--width" || argument == "--height") {
            int64_t size = 0;
            if (!intValue(320, 7680, &size)) {
                return result;
            }
            (argument == "--width" ? options.width : options.height) = static_cast<int>(size);
        } else if (argument == "--screenshot" || argument == "--stats" || argument == "--project" ||
                   argument == "--user-dir" || argument == "--input-script") {
            const char *text = value("a path");
            if (text == nullptr) {
                return result;
            }
            std::optional<std::filesystem::path> &target =
                argument == "--screenshot"     ? options.screenshot
                : argument == "--stats"        ? options.stats
                : argument == "--project"      ? options.project
                : argument == "--input-script" ? options.inputScript
                                               : options.userDir;
            target = std::filesystem::path(text);
        } else {
            result.error = "unknown option '" + std::string(argument) + "'";
            return result;
        }
    }
    return result;
}

const char *usageText() {
    return "usage: stok_editor [options]\n"
           "\n"
           "  --project PATH       open this .stokproj (or the folder holding one) instead of "
           "showing the project browser\n"
           "  --headless           no window (SDL dummy driver); with --screenshot the picture is "
           "rendered offscreen\n"
           "  --frames N           run N frames, then exit (default: until the window is closed)\n"
           "  --width N, --height N  window (or picture) size, 320..7680 (default 1600x900)\n"
           "  --screenshot PATH    save the last frame as PNG\n"
           "  --stats PATH         write the run's counters as JSON\n"
           "  --user-dir PATH      the folder behind user:// (settings, saved layout); default "
           "%APPDATA%\\Stokbrot\\editor\n"
           "  --input-script PATH  play scripted input (see stok/platform/input_script.hpp) "
           "instead of the real mouse and keyboard\n"
           "  --perf-panel         open the Performance panel at startup\n"
           "  --wait-for-cook      after --frames, run on until the background cook of the project "
           "has finished and been shown\n"
           "  --test-do FRAME:ACTION[:ARG]   tests: click something at a frame (new_scene, "
           "open_scene:F, save_as:F, save, answer_save|discard|cancel, close,\n"
           "                       add_cube, add_plane, duplicate, delete, play, stop, "
           "play_in_player); repeatable\n"
           "  --test-close-project-frame N, --test-switch-project PATH, --test-cancel-cook-frame N "
           "  tests: do that at frame N\n"
           "  --reset-layout       ignore the saved window layout and build the default one\n"
           "\n"
           "jobs without a window (print the result, then exit):\n"
           "  --list-templates     one line per project template: id, name, description\n"
           "  --new-project NAME   create the project NAME from a template and print the path of "
           "its .stokproj\n"
           "    --template ID      the template (default: empty)\n"
           "    --dir PATH         the folder the project folder is created in (default: the "
           "current folder)\n"
           "  --templates-dir PATH the folder with the templates (default: templates/ next to the "
           "executable)\n"
           "\n"
           "  --help               this text\n"
           "\n"
           "exit codes: 0 ok, 1 runtime failure, 2 bad command line, 3 project or input file "
           "missing or invalid\n";
}

} // namespace stok::editor
