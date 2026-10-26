#include "auto_cooker.hpp"

#include "stok/core/frame_stats.hpp"
#include "stok/core/log.hpp"
#include "stok/core/profile.hpp"

#include <nlohmann/json.hpp>

#include <atomic>
#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <functional>
#include <fstream>
#include <map>
#include <mutex>
#include <sstream>
#include <thread>
#include <vector>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

STOK_DEFINE_LOG_CATEGORY(AutoCook, "autocook")

namespace stok::editor {

namespace fs = std::filesystem;

namespace {

struct FileState {
    int64_t size = 0;
    fs::file_time_type time;
    bool operator==(const FileState &other) const { return size == other.size && time == other.time; }
};
using Snapshot = std::map<std::string, FileState>;

Snapshot takeSnapshot(const fs::path &assetsFolder) {
    Snapshot snapshot;
    std::error_code ec;
    if (!fs::is_directory(assetsFolder, ec)) {
        return snapshot;
    }
    for (fs::recursive_directory_iterator it(assetsFolder, fs::directory_options::skip_permission_denied, ec), end; !ec && it != end; it.increment(ec)) {
        std::error_code fileError;
        if (!it->is_regular_file(fileError)) {
            continue;
        }
        const auto size = it->file_size(fileError);
        const auto time = it->last_write_time(fileError);
        if (!fileError) {
            snapshot[it->path().generic_string()] = {static_cast<int64_t>(size), time};
        }
    }
    return snapshot;
}

// Runs `program arguments...` without a window, stdout and stderr into `outputFile`, and waits. The exit code, -1 if it could not start, CANCELLED
// if `cancel` became true (the process is terminated). `tick` is called about every 100 ms while it runs.
constexpr int CANCELLED = -2;
int runHidden(const fs::path &program, const std::vector<std::string> &arguments, const fs::path &outputFile, const std::atomic<bool> &cancel,
              const std::function<void()> &tick) {
#ifdef _WIN32
    std::wstring command = L"\"" + program.wstring() + L"\"";
    for (const std::string &argument : arguments) {
        command += L" \"" + fs::path(argument).wstring() + L"\"";
    }
    SECURITY_ATTRIBUTES inherit{sizeof(SECURITY_ATTRIBUTES), nullptr, TRUE};
    HANDLE out = CreateFileW(outputFile.c_str(), GENERIC_WRITE, FILE_SHARE_READ, &inherit, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (out == INVALID_HANDLE_VALUE) {
        return -1;
    }
    // Only `out` may be inherited: the C runtime opens files inheritable, and a child that held the editor's half-written temp file (the recent
    // projects list, the layout) would make its rename fail.
    SIZE_T attributeBytes = 0;
    InitializeProcThreadAttributeList(nullptr, 1, 0, &attributeBytes);
    std::vector<char> attributeStorage(attributeBytes);
    auto *attributes = reinterpret_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(attributeStorage.data());
    HANDLE inheritList[1] = {out};
    if (!InitializeProcThreadAttributeList(attributes, 1, 0, &attributeBytes)
        || !UpdateProcThreadAttribute(attributes, 0, PROC_THREAD_ATTRIBUTE_HANDLE_LIST, inheritList, sizeof(inheritList), nullptr, nullptr)) {
        CloseHandle(out);
        return -1;
    }
    STARTUPINFOEXW startup{};
    startup.StartupInfo.cb = sizeof(startup);
    startup.StartupInfo.dwFlags = STARTF_USESTDHANDLES;
    startup.StartupInfo.hStdInput = nullptr;
    startup.StartupInfo.hStdOutput = out;
    startup.StartupInfo.hStdError = out;
    startup.lpAttributeList = attributes;
    PROCESS_INFORMATION info{};
    const BOOL started = CreateProcessW(nullptr, command.data(), nullptr, nullptr, TRUE, CREATE_NO_WINDOW | EXTENDED_STARTUPINFO_PRESENT, nullptr, nullptr,
                                        &startup.StartupInfo, &info);
    DeleteProcThreadAttributeList(attributes);
    CloseHandle(out);
    if (!started) {
        return -1;
    }
    bool cancelled = false;
    while (WaitForSingleObject(info.hProcess, 100) == WAIT_TIMEOUT) {
        if (cancel) {
            TerminateProcess(info.hProcess, 1);
            WaitForSingleObject(info.hProcess, 5000);
            cancelled = true;
            break;
        }
        tick();
    }
    DWORD code = 1;
    GetExitCodeProcess(info.hProcess, &code);
    CloseHandle(info.hProcess);
    CloseHandle(info.hThread);
    return cancelled ? CANCELLED : static_cast<int>(code);
#else
    std::string command = "\"" + program.string() + "\"";
    for (const std::string &argument : arguments) {
        command += " \"" + argument + "\"";
    }
    command += " > \"" + outputFile.string() + "\" 2>&1";
    (void)cancel;
    (void)tick;
    return std::system(command.c_str());
#endif
}

std::string readAll(const fs::path &file) {
    std::ifstream in(file, std::ios::binary);
    std::ostringstream text;
    text << in.rdbuf();
    return text.str();
}

std::string fileName(const std::string &virtualPath) {
    const size_t slash = virtualPath.find_last_of('/');
    return slash == std::string::npos ? virtualPath : virtualPath.substr(slash + 1);
}

} // namespace

struct AutoCooker::Impl {
    Config config;
    fs::path assetsFolder;
    fs::path outputFile;
    fs::path progressFile;
    std::atomic<bool> cancelRequested{false};

    mutable std::mutex mutex; // guards everything below
    std::condition_variable wake;
    bool stop = false;
    bool requested = true; // the first round happens at startup
    Status status;
    std::vector<Guid> cookedGuids;
    int64_t scans = 0;
    int64_t lastRunMs = 0;
    std::thread thread;

    void setStatus(std::string text, bool error) {
        std::lock_guard lock(mutex);
        status.text = std::move(text);
        status.error = error;
    }

    // Reads the cooker's progress file (JSON lines, see `stok_cooker cook --progress-file`) and puts the newest state in the status.
    std::string lastProgressLine;
    void readProgress() {
        const std::string text = readAll(progressFile);
        size_t end = text.find_last_not_of("\r\n");
        if (end == std::string::npos) {
            return;
        }
        const size_t start = text.find_last_of('\n', end);
        const std::string line = text.substr(start == std::string::npos ? 0 : start + 1, end - (start == std::string::npos ? 0 : start + 1) + 1);
        if (line == lastProgressLine) {
            return;
        }
        lastProgressLine = line;
        const nlohmann::json event = nlohmann::json::parse(line, nullptr, false);
        if (!event.is_object()) {
            return; // a line that is still being written
        }
        const std::string kind = event.value("event", "");
        if (kind != "asset" && kind != "texture") {
            return;
        }
        std::string name = fileName(event.value("path", ""));
        if (const size_t dot = name.find_last_of('.'); dot != std::string::npos && dot != 0) {
            name.resize(dot);
        }
        const int64_t index = event.value("index", int64_t{0}), total = event.value("total", int64_t{0});
        const int64_t done = kind == "texture" ? event.value("done", int64_t{0}) : 0, textures = event.value("textures", int64_t{0});
        std::string progress = "Cooking " + name;
        if (textures > 0) {
            progress += " " + std::to_string(done) + "/" + std::to_string(textures) + " textures";
        }
        if (total > 1) {
            progress += " (asset " + std::to_string(index) + "/" + std::to_string(total) + ")";
        }
        std::lock_guard lock(mutex);
        status.progress = std::move(progress);
        status.fraction = textures > 0 ? std::min(1.0, static_cast<double>(done) / static_cast<double>(textures)) : -1.0;
    }

    // One round: scan --fix, then cook.
    void runRound() {
        STOK_PROFILE_ZONE("auto cook round");
        const auto started = std::chrono::steady_clock::now();
        lastProgressLine.clear();
        {
            std::lock_guard lock(mutex);
            if (stop) {
                return; // the destructor is waiting: do not start a process
            }
            cancelRequested = false;
            status.running = true;
            status.progress.clear();
            status.fraction = -1.0;
            status.cancelled = false;
            status.text.clear(); // a round that finds nothing to cook says nothing; the callers know from the Assets panel when work is pending
            status.error = false;
        }
        const std::string project = config.projectFolder.string();

        const auto nothing = [] {};
        int code = runHidden(config.cookerExe, {"scan", "--project", project, "--fix"}, outputFile, cancelRequested, nothing);
        {
            std::lock_guard lock(mutex);
            ++scans;
        }
        if (code == CANCELLED) {
            finishCancelled(started);
            return;
        }
        if (code == -1) {
            STOK_LOG_ERROR(AutoCook, "cannot start {}", config.cookerExe.string());
            std::lock_guard lock(mutex);
            status.running = false;
            status.text = "Cannot start stok_cooker (" + config.cookerExe.filename().string() + " not found next to the editor)";
            status.error = true;
            return;
        }
        if (code != 0) {
            STOK_LOG_WARN(AutoCook, "scan reported asset errors (exit {}); cooking what is valid", code);
        }

        std::vector<std::string> cookArguments = {"cook", "--project", project, "--progress-file", progressFile.string()};
        if (config.fast) {
            cookArguments.push_back("--fast");
        }
        if (config.testDelayMs != 0) {
            cookArguments.push_back("--test-delay-ms");
            cookArguments.push_back(std::to_string(config.testDelayMs));
        }
        std::error_code removeError;
        fs::remove(progressFile, removeError);
        code = runHidden(config.cookerExe, cookArguments, outputFile, cancelRequested, [this] { readProgress(); });
        if (code == CANCELLED) {
            finishCancelled(started);
            return;
        }
        const std::string output = readAll(outputFile);
        const nlohmann::json report = nlohmann::json::parse(output, nullptr, false);
        std::vector<Guid> cooked;
        std::vector<std::string> failures;
        std::string lastCooked;
        int64_t cookedCount = 0;
        if (report.is_object() && report.contains("assets")) {
            for (const nlohmann::json &item : report["assets"]) {
                const std::string state = item.value("status", "");
                const std::string path = item.value("path", "");
                if (state == "cooked") {
                    if (const auto guid = Guid::parse(item.value("guid", ""))) {
                        cooked.push_back(*guid);
                    }
                    lastCooked = fileName(path);
                    ++cookedCount;
                    STOK_LOG_INFO(AutoCook, "cooked {} ({} ms)", path, item.value("ms", 0.0));
                } else if (state == "failed") {
                    failures.push_back(path + ": " + item.value("message", std::string("failed")));
                    STOK_LOG_ERROR(AutoCook, "cook failed: {}: {}", path, item.value("message", std::string("failed")));
                }
            }
        } else if (code != 0) {
            // the scan found asset errors (duplicate GUIDs, bad .meta) and nothing was cooked, or the cooker crashed
            failures.push_back("stok_cooker exit " + std::to_string(code) + ": " + output.substr(0, 200));
            STOK_LOG_ERROR(AutoCook, "cook did not run (exit {}): {}", code, output.substr(0, 400));
        }

        std::lock_guard lock(mutex);
        status.running = false;
        status.progress.clear();
        status.fraction = -1.0;
        ++status.runs;
        status.cooked += cookedCount;
        status.failed += static_cast<int64_t>(failures.size());
        status.failures = failures;
        cookedGuids.insert(cookedGuids.end(), cooked.begin(), cooked.end());
        lastRunMs = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - started).count();
        if (!failures.empty()) {
            status.text = "Cook failed: " + failures.front() + (failures.size() > 1 ? " (+" + std::to_string(failures.size() - 1) + " more)" : "");
            status.error = true;
        } else if (cookedCount > 0) {
            status.text = cookedCount == 1 ? "Cooked " + lastCooked : "Cooked " + std::to_string(cookedCount) + " assets";
            status.error = false;
        } else {
            status.text.clear();
            status.error = false;
        }
    }

    void finishCancelled(std::chrono::steady_clock::time_point started) {
        STOK_LOG_WARN(AutoCook, "cook cancelled");
        std::lock_guard lock(mutex);
        status.running = false;
        status.progress.clear();
        status.fraction = -1.0;
        ++status.runs;
        status.cancelled = true;
        status.text = "Cook cancelled";
        status.error = false;
        lastRunMs = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - started).count();
    }

    void loop() {
        Snapshot last = takeSnapshot(assetsFolder);
        std::unique_lock lock(mutex);
        while (!stop) {
            wake.wait_for(lock, std::chrono::milliseconds(config.intervalMs), [&] { return stop || requested; });
            if (stop) {
                break;
            }
            bool run = requested;
            requested = false;
            if (!run) {
                lock.unlock();
                Snapshot now = takeSnapshot(assetsFolder);
                run = now != last;
                lock.lock();
                if (run) {
                    last = std::move(now);
                }
            }
            if (!run) {
                continue;
            }
            lock.unlock();
            runRound();
            // the scan may have written new .meta files: they are not a new change; a source edited during the round still is
            for (const auto &[path, state] : takeSnapshot(assetsFolder)) {
                if (!last.contains(path) && path.ends_with(".meta")) {
                    last[path] = state;
                }
            }
            lock.lock();
        }
    }
};

AutoCooker::AutoCooker(Config config) : impl_(std::make_unique<Impl>()) {
    impl_->config = std::move(config);
    impl_->assetsFolder = impl_->config.projectFolder / "assets";
    std::error_code ec;
    fs::create_directories(impl_->config.projectFolder / ".cache", ec);
    impl_->outputFile = impl_->config.projectFolder / ".cache" / "auto_cook_output.txt";
    impl_->progressFile = impl_->config.projectFolder / ".cache" / "auto_cook_progress.jsonl";
    impl_->status.running = true; // the first round is queued
    STOK_LOG_INFO(AutoCook, "auto cook watching {} with {}", impl_->assetsFolder.string(), impl_->config.cookerExe.string());
    impl_->thread = std::thread([this] { impl_->loop(); });
}

AutoCooker::~AutoCooker() {
    {
        std::lock_guard lock(impl_->mutex);
        impl_->stop = true;
    }
    impl_->cancelRequested = true; // terminates the cooker process of a round in progress: no waiting for minutes
    impl_->wake.notify_all();
    if (impl_->thread.joinable()) {
        impl_->thread.join();
    }
}

std::vector<Guid> AutoCooker::poll() {
    std::lock_guard lock(impl_->mutex);
    return std::exchange(impl_->cookedGuids, {});
}

void AutoCooker::cancel() {
    impl_->cancelRequested = true;
}

void AutoCooker::requestCook() {
    {
        std::lock_guard lock(impl_->mutex);
        impl_->requested = true;
        impl_->status.running = true;
    }
    impl_->wake.notify_all();
}

AutoCooker::Status AutoCooker::status() const {
    std::lock_guard lock(impl_->mutex);
    return impl_->status;
}

void AutoCooker::publishStats(FrameStats &stats) const {
    std::lock_guard lock(impl_->mutex);
    stats.setCounter("editor.cook.runs", impl_->status.runs);
    stats.setCounter("editor.cook.cooked", impl_->status.cooked);
    stats.setCounter("editor.cook.failed", impl_->status.failed);
    stats.setCounter("editor.cook.running", impl_->status.running ? 1 : 0);
    stats.setCounter("editor.cook.scans", impl_->scans);
    stats.setCounter("editor.cook.last_run_ms", impl_->lastRunMs);
}

} // namespace stok::editor
