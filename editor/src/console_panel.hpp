#pragma once

#include "stok/core/cvar.hpp"
#include "stok/core/log.hpp"

#include <cstdint>
#include <functional>
#include <string>
#include <vector>

namespace stok {
class FrameStats;
}

namespace stok::editor {

// The Console panel (Task 6.8) with three tabs:
//   Log:   the engine's log lines (stok::logHistory) with a level, a category and a text filter, Clear and auto-scroll.
//   CVars: every cvar with a filter; a value is edited in place and applied on the Runtime layer (validators and read-only flags of the registry apply).
//   Stats: frame time (last, average, worst of the last 120 frames, a graph) and every counter the editor publishes, with a filter.
//
//   ConsolePanel console(CVarRegistry::global());
//   console.setStatsSource([&](FrameStats &stats) { scene->publishStats(stats); ... });   // called each frame the Stats tab is visible
//   shell.setPanelContent("Console", [&] { console.draw(); });
//   console.recordFrame(milliseconds);                                                     // every frame
class ConsolePanel {
  public:
    // `initialLevel` is the Log tab's minimum level; headless runs (golden pictures) use Warn because Info lines carry times and temp paths.
    explicit ConsolePanel(CVarRegistry &cvars, LogLevel initialLevel = LogLevel::Info) : cvars_(cvars), minimumLevel_(static_cast<int>(initialLevel)) {}

    void setStatsSource(std::function<void(FrameStats &)> source) { statsSource_ = std::move(source); }
    // U7: a double click on a log line that names a source position (a compiler error) calls this with the file and the line.
    void setOpenHandler(std::function<void(const std::string &, int)> handler) { openHandler_ = std::move(handler); }
    void recordFrame(double milliseconds);
    // Reads the log lines written since the last call (every frame, also while the panel is hidden: the log module keeps a finite history).
    void poll();
    // Runs inside the panel's ImGui window.
    void draw();

    // Applies "name value" as the Console tab's input line would; false and a message when refused.
    bool setCVar(const std::string &name, const std::string &text, std::string *error);

    size_t logLines() const { return entries_.size(); }
    // editor.console.log_lines (kept), .log_shown (after the filters), .cvar_edits, .cvar_refused, .stat_counters (shown in the Stats tab)
    void publishStats(FrameStats &stats) const;

  private:
    void drawLog();
    void drawCVars();
    void drawStats();

    CVarRegistry &cvars_;
    std::function<void(FrameStats &)> statsSource_;
    std::function<void(const std::string &, int)> openHandler_;

    // log
    std::vector<LogEntry> entries_;
    uint64_t lastSerial_ = 0;
    int minimumLevel_;
    int categoryIndex_ = 0; // 0 = all
    char logFilter_[64] = "";
    bool autoScroll_ = true;
    int64_t logShown_ = 0;

    // cvars
    char cvarFilter_[64] = "";
    std::string cvarMessage_;
    int64_t cvarEdits_ = 0;
    int64_t cvarRefused_ = 0;

    // stats
    char statFilter_[64] = "";
    std::vector<float> frameTimes_; // a ring of the last FRAME_HISTORY frames
    size_t frameHead_ = 0;
    int64_t statCounters_ = 0;
};

} // namespace stok::editor
