#pragma once

#include "stok/core/frame_stats.hpp"

#include <cstdint>
#include <filesystem>
#include <string>
#include <utility>
#include <vector>

namespace stok::editor {

// Task 13.1: "Play in Player": runs stok_player.exe as a child process in a normal window (its
// console window stays hidden). Its stdout and stderr are read in poll() and written to the log
// under the category "player", so they show in the Console panel. Only one runs at a time; the
// editor ends it on exit.
//
//   if (!process.running()) { process.start(playerExe, {"--project", dir, "--scene", file},
//   &error); } process.poll();   // every frame
class PlayerProcess {
public:
    // `label` names the process in the log, `statPrefix` the stats (Task 12.2 reuses the class for `stok_cooker export`).
    explicit PlayerProcess(std::string label = "the player", std::string statPrefix = "editor.player_process")
        : label_(std::move(label)), statPrefix_(std::move(statPrefix)) {}
    ~PlayerProcess();
    PlayerProcess(const PlayerProcess &) = delete;
    PlayerProcess &operator=(const PlayerProcess &) = delete;

    // False and a message when a player runs already or the process cannot be created.
    bool start(const std::filesystem::path &exe, const std::vector<std::string> &arguments,
               std::string *error);
    bool running();
    // Forwards the new output lines to the log; notices the end of the process (logs its exit
    // code).
    void poll();
    void terminate();
    int64_t lastExitCode() const { return lastExit_; }

    // editor.player_process.starts, .running, .lines, .last_exit_code
    void publishStats(FrameStats &stats) const;

private:
    struct Impl;
    Impl *impl_ = nullptr;
    std::string label_;
    std::string statPrefix_;
    int64_t starts_ = 0;
    int64_t lines_ = 0;
    int64_t lastExit_ = 0;
};

} // namespace stok::editor
