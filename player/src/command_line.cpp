#include "command_line.hpp"

#include <charconv>
#include <string_view>

namespace stok::player {

namespace {

template <typename Integer>
bool parseInteger(std::string_view text, Integer &value) {
    const char *end = text.data() + text.size();
    auto [pointer, ec] = std::from_chars(text.data(), end, value);
    return ec == std::errc{} && pointer == end;
}

} // namespace

ParseResult parseCommandLine(int argc, const char *const *argv) {
    ParseResult result;
    CommandLine &options = result.options;

    for (int i = 1; i < argc; ++i) {
        const std::string_view flag = argv[i];

        // flags that take a value consume the next argument
        auto value = [&](std::string_view &out) {
            if (i + 1 >= argc) {
                result.error = std::string(flag) + " needs a value";
                return false;
            }
            out = argv[++i];
            return true;
        };

        std::string_view text;
        if (flag == "--help" || flag == "-h") {
            options.help = true;
        } else if (flag == "--headless") {
            options.headless = true;
        } else if (flag == "--frames") {
            int64_t frames = 0;
            if (!value(text)) {
                return result;
            }
            if (!parseInteger(text, frames) || frames < 0) {
                result.error = "--frames expects a non-negative integer, got '" + std::string(text) + "'";
                return result;
            }
            options.frames = frames;
        } else if (flag == "--seed") {
            if (!value(text)) {
                return result;
            }
            if (!parseInteger(text, options.seed)) {
                result.error = "--seed expects a non-negative integer, got '" + std::string(text) + "'";
                return result;
            }
        } else if (flag == "--screenshot") {
            if (!value(text)) {
                return result;
            }
            options.screenshot = std::filesystem::path(text);
        } else if (flag == "--stats") {
            if (!value(text)) {
                return result;
            }
            options.stats = std::filesystem::path(text);
        } else if (flag == "--project") {
            if (!value(text)) {
                return result;
            }
            options.project = std::filesystem::path(text);
        } else if (flag == "--log") {
            if (!value(text)) {
                return result;
            }
            options.logFile = std::filesystem::path(text);
        } else if (flag == "--log-level") {
            if (!value(text)) {
                return result;
            }
            stok::LogLevel level = stok::LogLevel::Info;
            if (!stok::parseLogLevel(text, level)) {
                result.error = "--log-level expects trace, debug, info, warn, error, critical or off, got '" +
                               std::string(text) + "'";
                return result;
            }
            options.logLevel = level;
        } else if (flag == "--set") {
            if (!value(text)) {
                return result;
            }
            if (text.find('=') == std::string_view::npos || text.front() == '=') {
                result.error = "--set expects name=value, got '" + std::string(text) + "'";
                return result;
            }
            options.set.emplace_back(text);
        } else if (flag == "--user-config") {
            if (!value(text)) {
                return result;
            }
            options.userConfig = std::filesystem::path(text);
        } else if (flag == "--save-config") {
            options.saveConfig = true;
        } else if (flag == "--input-script") {
            if (!value(text)) {
                return result;
            }
            options.inputScript = std::filesystem::path(text);
        } else {
            result.error = "unknown argument '" + std::string(flag) + "'";
            return result;
        }
    }
    if (options.saveConfig && !options.userConfig) {
        result.error = "--save-config needs --user-config PATH (the file to write)";
    }
    return result;
}

const char *usageText() {
    return "usage: stok_player [options]\n"
           "\n"
           "options:\n"
           "  --headless            run without a window (recorded in the stats; no window exists yet)\n"
           "  --frames N            run exactly N frames, then exit (default: until Ctrl+C)\n"
           "  --project PATH        open a project: a .stokproj file or a folder containing one\n"
           "  --stats PATH          write run statistics (frame times, counters) as JSON\n"
           "  --screenshot PATH     save the last frame as PNG (not available until Task 2.4)\n"
           "  --input-script PATH   load a scripted input file {\"events\": [...]} (events are not\n"
           "                        executed until Task 1.8; the file is validated and counted)\n"
           "  --seed N              random seed, recorded in the stats (default 0)\n"
           "  --set NAME=VALUE      set a console variable (cvar) for this run; repeatable\n"
           "  --user-config PATH    load the user cvar layer from this file (missing is fine)\n"
           "  --save-config         write the changed saved cvars to --user-config after a successful run\n"
           "  --log PATH            also write the log to this file\n"
           "  --log-level LEVEL     minimum log level for every category (default info)\n"
           "  -h, --help            show this text\n"
           "\n"
           "exit codes:\n"
           "  0 ok   1 runtime failure   2 usage error (also: a bad --set)   3 input file missing or invalid\n"
           "  4 feature not available yet\n";
}

} // namespace stok::player
