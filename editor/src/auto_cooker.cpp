#include "auto_cooker.hpp"

#include "stok/core/frame_stats.hpp"
#include "stok/core/log.hpp"
#include "stok/core/profile.hpp"

#include <nlohmann/json.hpp>

#include <atomic>
#include <chrono>
#include <condition_variable>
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

// Runs `program arguments...` without a window, stdout and stderr into `outputFile`, and waits. The exit code, or -1 if it could not start.
int runHidden(const fs::path &program, const std::vector<std::string> &arguments, const fs::path &outputFile) {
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
    command += " > \"" + outputFile.string() + "\" 2>&1";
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

    // One round: scan --fix, then cook. Returns true if the assets folder should be looked at again (the scan wrote .meta files).
    void runRound() {
        STOK_PROFILE_ZONE("auto cook round");
        const auto started = std::chrono::steady_clock::now();
        {
            std::lock_guard lock(mutex);
            status.running = true;
            status.text.clear(); // a round that finds nothing to cook says nothing; the callers know from the Assets panel when work is pending
            status.error = false;
        }
        const std::string project = config.projectFolder.string();

        int code = runHidden(config.cookerExe, {"scan", "--project", project, "--fix"}, outputFile);
        {
            std::lock_guard lock(mutex);
            ++scans;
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

        code = runHidden(config.cookerExe, {"cook", "--project", project}, outputFile);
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
    impl_->status.running = true; // the first round is queued
    STOK_LOG_INFO(AutoCook, "auto cook watching {} with {}", impl_->assetsFolder.string(), impl_->config.cookerExe.string());
    impl_->thread = std::thread([this] { impl_->loop(); });
}

AutoCooker::~AutoCooker() {
    {
        std::lock_guard lock(impl_->mutex);
        impl_->stop = true;
    }
    impl_->wake.notify_all();
    if (impl_->thread.joinable()) {
        impl_->thread.join();
    }
}

std::vector<Guid> AutoCooker::poll() {
    std::lock_guard lock(impl_->mutex);
    return std::exchange(impl_->cookedGuids, {});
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
