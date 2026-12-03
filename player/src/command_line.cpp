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
        } else if (flag == "--headless-vulkan") {
            options.headless = true;
            options.headlessVulkan = true;
        } else if (flag == "--relative-mouse") {
            options.relativeMouse = true;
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
        } else if (flag == "--fixed-dt") {
            if (!value(text)) {
                return result;
            }
            double seconds = 0.0;
            const auto [end, ec] = std::from_chars(text.data(), text.data() + text.size(), seconds);
            if (ec != std::errc{} || end != text.data() + text.size() || !(seconds > 0.0) || seconds > 10.0) {
                result.error = "--fixed-dt expects a number of seconds greater than 0 and at most 10, got '" +
                               std::string(text) + "'";
                return result;
            }
            options.fixedDt = seconds;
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
        } else if (flag == "--user-dir") {
            if (!value(text)) {
                return result;
            }
            options.userDir = std::filesystem::path(text);
        } else if (flag == "--crash-test") {
            if (!value(text)) {
                return result;
            }
            if (text != "access" && text != "abort" && text != "exception") {
                result.error = "--crash-test expects access, abort or exception, got '" + std::string(text) + "'";
                return result;
            }
            options.crashTest = std::string(text);
        } else if (flag == "--audio-demo") {
            if (!value(text)) {
                return result;
            }
            double seconds = 0.0;
            const auto [end, ec] = std::from_chars(text.data(), text.data() + text.size(), seconds);
            if (ec != std::errc{} || end != text.data() + text.size() || !(seconds > 0.0) || seconds > 600.0) {
                result.error = "--audio-demo expects a number of seconds greater than 0 and at most 600, got '" + std::string(text) + "'";
                return result;
            }
            options.audioDemo = seconds;
        } else if (flag == "--dump-reference") {
            if (!value(text)) {
                return result;
            }
            options.dumpReference = std::filesystem::path(text);
        } else if (flag == "--bake-lightmaps") {
            options.bakeLightmaps = true;
        } else if (flag == "--force-no-ray-query") {
            options.forceNoRayQuery = true;
        } else if (flag == "--audio-dump") {
            if (!value(text)) {
                return result;
            }
            options.audioDump = std::filesystem::path(text);
        } else if (flag == "--benchmark") {
            if (!value(text)) {
                return result;
            }
            options.benchmark = std::string(text);
        } else if (flag == "--bench-out") {
            if (!value(text)) {
                return result;
            }
            options.benchOut = std::filesystem::path(text);
        } else if (flag == "--save-config") {
            options.saveConfig = true;
        } else if (flag == "--save-scene") {
            if (!value(text)) {
                return result;
            }
            options.saveScene = std::filesystem::path(text);
        } else if (flag == "--scene") {
            if (!value(text)) {
                return result;
            }
            options.scene = std::filesystem::path(text);
        } else if (flag == "--input-trace") {
            if (!value(text)) {
                return result;
            }
            options.inputTrace = std::filesystem::path(text);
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
    return result;
}

const char *usageText() {
    return "usage: stok_player [options]\n"
           "\n"
           "options:\n"
           "  --headless            no display: use SDL's dummy video driver (a window object still exists)\n"
           "  --headless-vulkan     --headless, and also create (and at exit destroy) the Vulkan device, without a\n"
           "                        swapchain; exit code 1 if no GPU has the required features\n"
           "  --relative-mouse      hide and capture the pointer and read raw, unaccelerated motion (use with --input-trace\n"
           "                        and --frames to check mouse input by hand; Alt+F4 closes the window)\n"
           "  --frames N            run exactly N rendered frames, then exit (default: until the window closes or Ctrl+C)\n"
           "  --fixed-dt SECONDS    advance the clock by this much every frame instead of real time (deterministic,\n"
           "                        no sleeping): N frames then give exactly floor(N*dt*tickRate) ticks\n"
           "  --project PATH        open a project: a .stokproj file or a folder containing one\n"
           "  --scene PATH          load this .scene file (a real or project:// path); without it the project's start scene\n"
           "                        is loaded, unless render.debug_model, render.debug_texture, render.test_scene or render.test_cube is set\n"
           "  --save-scene PATH     write the world to this .scene file when the run ends with exit code 0\n"
           "  --stats PATH          write run statistics (frame times, counters) as JSON (real or user:// path)\n"
           "  --screenshot PATH     save the last frame as PNG (creates the Vulkan device like --headless-vulkan;\n"
           "                        size and colour: --set render.width / render.height / render.clear_color)\n"
           "  --input-script PATH   play a scripted input file (events at given frames, see\n"
           "                        stok/platform/input_script.hpp); real devices are ignored while it runs\n"
           "  --input-trace PATH    write the input state of every frame as JSON (for tests and debugging)\n"
           "  --crash-test KIND     test hook: crash after start (access, abort or exception); a report lands in user://crashes\n"
           "  --audio-demo SECONDS  audio only (no window, no GPU): a hum orbits the listener and footsteps alternate left and\n"
           "                        right; plays on the default device, or with --headless renders offline\n"
           "  --audio-dump PATH     render offline into this float WAV instead of the device (deterministic; with --audio-demo the demo, else the run)\n"
           "  --bake-lightmaps      bake the lightmaps of the scene's Static meshes on the GPU (ray query), headless: needs --project, uses\n"
           "                        --scene or the start scene, writes project atlases + the scene (--save-scene PATH to keep the original);\n"
           "                        --set lightmap.bake.samples/.bounces/.seed/... ; exit 4 when the GPU has no ray query\n"
           "  --dump-reference PATH write every cvar (name, type, default, description) and every built-in component with its fields as JSON\n"
           "                        (used by tools/make_manual.py); combine with --frames 1\n"
           "  --force-no-ray-query  with --bake-lightmaps: act as if the GPU had no ray query (tests of the refusal)\n"
           "  --benchmark NAME      run the benchmark engine_assets/bench/NAME.json (its scene, frames, fixed dt, input script and cvars;\n"
           "                        --set still wins) and write the percentiles to bench_NAME.json (--bench-out PATH)\n"
           "  --seed N              random seed, recorded in the stats (default 0)\n"
           "  --set NAME=VALUE      set a console variable (cvar) for this run; repeatable\n"
           "  --user-dir PATH       the folder behind user:// (default %APPDATA%\\Stokbrot\\<project or player>)\n"
           "  --save-config         write the changed saved cvars to user://user.cfg after a successful run\n"
           "  --log PATH            also write the log to this file (a real path, or user://... once mounted)\n"
           "  --log-level LEVEL     minimum log level for every category (default info)\n"
           "  -h, --help            show this text\n"
           "\n"
           "exit codes:\n"
           "  0 ok   1 runtime failure   2 usage error (also: a bad --set)   3 input file missing or invalid\n"
           "  4 feature not available (not implemented yet, or --bake-lightmaps without ray query)\n";
}

} // namespace stok::player
