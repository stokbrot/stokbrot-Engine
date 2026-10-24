#pragma once

#include "stok/core/perf_recorder.hpp"

#include <atomic>
#include <filesystem>
#include <string>
#include <thread>
#include <vector>

namespace stok {
class FrameStats;
}

namespace stok::editor {

// The Performance panel (Task 10.0): the live CPU/GPU frame graph and GPU pass table of the editor's own renderer (the same widgets as the player's
// perf.overlay), and a "Run benchmark" button that starts `stok_player --headless --benchmark NAME` in the background and shows the result next to
// a saved baseline (user://perf/baseline_NAME.json, "Save as baseline").
//
//   PerfPanel perf(playerExe, benchDir, userDir / "perf");
//   shell.setPanelContent("Performance", [&] { perf.draw(projectRoot); });
//   perf.recordFrame(sample);                                 // every frame
class PerfPanel {
  public:
    PerfPanel(std::filesystem::path playerExe, std::filesystem::path benchDirectory, std::filesystem::path perfDirectory);
    ~PerfPanel();
    PerfPanel(const PerfPanel &) = delete;
    PerfPanel &operator=(const PerfPanel &) = delete;

    void recordFrame(PerfRecorder::Sample sample);
    // Runs inside the panel's ImGui window. `projectRoot` (may be empty) is passed to benchmarks that need a project (no render.test_scene).
    void draw(const std::filesystem::path &projectRoot);

    // Starts the benchmark in the background; false and a message when one runs already or the player or the benchmark is missing.
    bool startBenchmark(const std::string &name, const std::filesystem::path &projectRoot, std::string *error);
    bool benchmarkRunning() const { return running_.load(); }
    // Copies the last result of `name` over its baseline; false when there is no result.
    bool saveBaseline(const std::string &name, std::string *error);
    // Blocks until a running benchmark finished (tests, exit).
    void waitForBenchmark();

    const PerfRecorder &recorder() const { return recorder_; }
    // editor.perf.frames, .draws, .benchmarks_run, .benchmarks_failed, .baselines_saved, .benchmarks_available
    void publishStats(FrameStats &stats) const;

  private:
    void refreshBenchmarks();
    void drawComparison();

    std::filesystem::path playerExe_;
    std::filesystem::path benchDirectory_;
    std::filesystem::path perfDirectory_;
    PerfRecorder recorder_;
    std::vector<std::string> benchmarks_;
    int selected_ = 0;

    std::thread worker_;
    std::atomic<bool> running_{false};
    std::atomic<int> finishedCode_{-1}; // exit code of the last run; -1 = none yet
    std::string runningName_;
    std::string shownName_; // the benchmark whose result the table shows
    std::string message_;
    int64_t draws_ = 0; // frames the panel was visible
    int64_t benchmarksRun_ = 0;
    int64_t benchmarksFailed_ = 0;
    int64_t baselinesSaved_ = 0;
};

} // namespace stok::editor
