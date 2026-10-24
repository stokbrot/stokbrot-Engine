#include "perf_panel.hpp"

#include "stok/core/benchmark.hpp"
#include "stok/core/frame_stats.hpp"
#include "stok/core/log.hpp"
#include "stok/core/profile.hpp"
#include "stok/render/perf_overlay.hpp"

#include <imgui.h>
#include <nlohmann/json.hpp>

#include <algorithm>
#include <fstream>
#include <system_error>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

STOK_DECLARE_LOG_CATEGORY(Editor)

namespace stok::editor {

namespace fs = std::filesystem;

namespace {

// Runs `program arguments...` without a console window and waits; the exit code, or -1 when the process could not start.
int runHidden(const fs::path &program, const std::vector<std::string> &arguments) {
#ifdef _WIN32
    const auto quote = [](const std::wstring &text) { return L"\"" + text + L"\""; };
    std::wstring command = quote(program.wstring());
    for (const std::string &argument : arguments) {
        command += L" " + quote(fs::path(argument).wstring());
    }
    STARTUPINFOW startup{};
    startup.cb = sizeof(startup);
    PROCESS_INFORMATION info{};
    if (!CreateProcessW(nullptr, command.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr, nullptr, &startup, &info)) {
        return -1;
    }
    WaitForSingleObject(info.hProcess, INFINITE);
    DWORD code = 1;
    GetExitCodeProcess(info.hProcess, &code);
    CloseHandle(info.hProcess);
    CloseHandle(info.hThread);
    return static_cast<int>(code);
#else
    std::string command = "\"" + program.string() + "\"";
    for (const std::string &argument : arguments) {
        command += " \"" + argument + "\"";
    }
    return std::system(command.c_str());
#endif
}

nlohmann::json readJson(const fs::path &file) {
    std::ifstream in(file);
    return in ? nlohmann::json::parse(in, nullptr, false) : nlohmann::json();
}

} // namespace

PerfPanel::PerfPanel(fs::path playerExe, fs::path benchDirectory, fs::path perfDirectory)
    : playerExe_(std::move(playerExe)), benchDirectory_(std::move(benchDirectory)), perfDirectory_(std::move(perfDirectory)) {
    refreshBenchmarks();
}

PerfPanel::~PerfPanel() {
    waitForBenchmark();
}

void PerfPanel::recordFrame(PerfRecorder::Sample sample) {
    recorder_.addFrame(std::move(sample));
}

void PerfPanel::refreshBenchmarks() {
    benchmarks_.clear();
    std::error_code ec;
    for (const fs::directory_entry &entry : fs::directory_iterator(benchDirectory_, ec)) {
        const fs::path name = entry.path();
        // input scripts sit next to the benchmarks; only files that load as a benchmark are listed
        BenchmarkSpec spec;
        if (name.extension() == ".json" && loadBenchmark(name, &spec, nullptr)) {
            benchmarks_.push_back(spec.name);
        }
    }
    std::sort(benchmarks_.begin(), benchmarks_.end());
    selected_ = std::min(selected_, std::max(0, static_cast<int>(benchmarks_.size()) - 1));
}

bool PerfPanel::startBenchmark(const std::string &name, const fs::path &projectRoot, std::string *error) {
    STOK_PROFILE_ZONE("PerfPanel::startBenchmark");
    const auto fail = [&](std::string message) {
        if (error) {
            *error = std::move(message);
        }
        return false;
    };
    if (running_.load()) {
        return fail("a benchmark is running already");
    }
    std::error_code ec;
    if (!fs::exists(playerExe_, ec)) {
        return fail("cannot find the player at " + playerExe_.string());
    }
    BenchmarkSpec spec;
    std::string specError;
    if (!loadBenchmark(benchDirectory_ / (name + ".json"), &spec, &specError)) {
        return fail(specError);
    }
    if (worker_.joinable()) {
        worker_.join();
    }
    fs::create_directories(perfDirectory_, ec);
    const fs::path result = perfDirectory_ / ("last_" + name + ".json");
    fs::remove(result, ec);
    // a benchmark with its own test scene needs no project; the others (level) run in the open project
    const bool ownScene = std::any_of(spec.cvars.begin(), spec.cvars.end(), [](const auto &cvar) { return cvar.first == "render.test_scene"; });
    std::vector<std::string> arguments = {"--headless", "--benchmark", name, "--bench-out", result.string(), "--user-dir", (perfDirectory_ / "run_user").string()};
    if (!ownScene && !projectRoot.empty()) {
        arguments.push_back("--project");
        arguments.push_back(projectRoot.string());
    }
    runningName_ = name;
    running_ = true;
    finishedCode_ = -1;
    message_ = "running " + name + " ...";
    worker_ = std::thread([this, arguments = std::move(arguments)] {
        finishedCode_ = runHidden(playerExe_, arguments);
        running_ = false;
    });
    STOK_LOG_INFO(Editor, "started benchmark {}", name);
    return true;
}

void PerfPanel::waitForBenchmark() {
    if (worker_.joinable()) {
        worker_.join();
    }
}

bool PerfPanel::saveBaseline(const std::string &name, std::string *error) {
    std::error_code ec;
    const fs::path last = perfDirectory_ / ("last_" + name + ".json");
    if (!fs::exists(last, ec)) {
        if (error) {
            *error = "no result for " + name + " yet";
        }
        return false;
    }
    fs::copy_file(last, perfDirectory_ / ("baseline_" + name + ".json"), fs::copy_options::overwrite_existing, ec);
    if (ec) {
        if (error) {
            *error = ec.message();
        }
        return false;
    }
    ++baselinesSaved_;
    return true;
}

void PerfPanel::drawComparison() {
    const fs::path last = perfDirectory_ / ("last_" + shownName_ + ".json");
    const nlohmann::json now = readJson(last);
    if (!now.is_object()) {
        return;
    }
    const nlohmann::json before = readJson(perfDirectory_ / ("baseline_" + shownName_ + ".json"));
    const bool haveBaseline = before.is_object();
    ImGui::Text("%s on %s, %lld frames at %lldx%lld", shownName_.c_str(), now.value("device", "?").c_str(), static_cast<long long>(now.value("frames", 0)),
                static_cast<long long>(now.value("width", 0)), static_cast<long long>(now.value("height", 0)));
    if (!haveBaseline) {
        ImGui::TextUnformatted("no baseline saved yet");
    }
    if (ImGui::BeginTable("##perf_compare", 4, ImGuiTableFlags_SizingFixedFit | ImGuiTableFlags_RowBg)) {
        ImGui::TableSetupColumn("p50 ms");
        ImGui::TableSetupColumn("baseline");
        ImGui::TableSetupColumn("now");
        ImGui::TableSetupColumn("change");
        ImGui::TableHeadersRow();
        const auto row = [&](const std::string &label, const nlohmann::json &baseValue, const nlohmann::json &nowValue) {
            if (!nowValue.is_number()) {
                return;
            }
            ImGui::TableNextRow();
            ImGui::TableSetColumnIndex(0);
            ImGui::TextUnformatted(label.c_str());
            ImGui::TableSetColumnIndex(2);
            ImGui::Text("%.3f", nowValue.get<double>());
            if (baseValue.is_number() && baseValue.get<double>() > 0.0) {
                const double change = (nowValue.get<double>() / baseValue.get<double>() - 1.0) * 100.0;
                ImGui::TableSetColumnIndex(1);
                ImGui::Text("%.3f", baseValue.get<double>());
                ImGui::TableSetColumnIndex(3);
                ImGui::TextColored(change > 5.0 ? ImVec4(1.0f, 0.45f, 0.4f, 1.0f) : change < -5.0 ? ImVec4(0.5f, 0.9f, 0.5f, 1.0f) : ImVec4(0.8f, 0.8f, 0.8f, 1.0f),
                                   "%+.1f%%", change);
            }
        };
        const auto field = [](const nlohmann::json &doc, const char *block, const char *key) {
            const auto it = doc.find(block);
            return it != doc.end() && it->is_object() && it->contains(key) ? (*it)[key] : nlohmann::json();
        };
        row("CPU", field(before, "cpuMs", "p50"), field(now, "cpuMs", "p50"));
        row("GPU", field(before, "gpuMs", "p50"), field(now, "gpuMs", "p50"));
        if (const auto passes = now.find("passesMs"); passes != now.end() && passes->is_object()) {
            for (const auto &[name, block] : passes->items()) {
                const auto base = before.find("passesMs");
                nlohmann::json baseValue;
                if (base != before.end() && base->is_object() && base->contains(name) && (*base)[name].contains("p50")) {
                    baseValue = (*base)[name]["p50"];
                }
                row(name, baseValue, block.value("p50", 0.0));
            }
        }
        ImGui::EndTable();
    }
}

void PerfPanel::draw(const fs::path &projectRoot) {
    STOK_PROFILE_ZONE("PerfPanel::draw");
    ++draws_;
    drawPerfWidgets(recorder_);
    ImGui::Separator();
    if (benchmarks_.empty()) {
        ImGui::TextUnformatted("no benchmarks found next to the editor (engine_assets/bench)");
        return;
    }
    ImGui::SetNextItemWidth(180.0f);
    if (ImGui::BeginCombo("##benchmark", benchmarks_[static_cast<size_t>(selected_)].c_str())) {
        for (int i = 0; i < static_cast<int>(benchmarks_.size()); ++i) {
            if (ImGui::Selectable(benchmarks_[static_cast<size_t>(i)].c_str(), i == selected_)) {
                selected_ = i;
            }
        }
        ImGui::EndCombo();
    }
    const std::string &name = benchmarks_[static_cast<size_t>(selected_)];
    ImGui::SameLine();
    ImGui::BeginDisabled(running_.load());
    if (ImGui::Button("Run benchmark")) {
        std::string error;
        if (!startBenchmark(name, projectRoot, &error)) {
            message_ = error;
            ++benchmarksFailed_;
        }
    }
    ImGui::EndDisabled();
    ImGui::SameLine();
    if (ImGui::Button("Save as baseline")) {
        std::string error;
        message_ = saveBaseline(name, &error) ? "baseline saved for " + name : error;
    }
    if (!running_.load() && finishedCode_.load() != -1 && !runningName_.empty()) { // a run just finished
        const int code = finishedCode_.exchange(-1);
        waitForBenchmark();
        ++benchmarksRun_;
        if (code == 0) {
            shownName_ = runningName_;
            message_ = "finished " + runningName_;
        } else {
            ++benchmarksFailed_;
            message_ = "benchmark " + runningName_ + " failed (exit code " + std::to_string(code) + ")";
        }
        runningName_.clear();
    }
    if (!message_.empty()) {
        ImGui::TextUnformatted(message_.c_str());
    }
    if (!shownName_.empty()) {
        drawComparison();
    }
}

void PerfPanel::publishStats(FrameStats &stats) const {
    stats.setCounter("editor.perf.frames", recorder_.totalFrames());
    stats.setCounter("editor.perf.draws", draws_);
    stats.setCounter("editor.perf.benchmarks_available", static_cast<int64_t>(benchmarks_.size()));
    stats.setCounter("editor.perf.benchmarks_run", benchmarksRun_);
    stats.setCounter("editor.perf.benchmarks_failed", benchmarksFailed_);
    stats.setCounter("editor.perf.baselines_saved", baselinesSaved_);
}

} // namespace stok::editor
