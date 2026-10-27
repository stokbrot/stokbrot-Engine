#include "player_process.hpp"

#include "code_tools.hpp"

#include "stok/core/log.hpp"
#include "stok/core/profile.hpp"

#include <mutex>
#include <thread>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

STOK_DEFINE_LOG_CATEGORY(PlayerProc, "player")

namespace stok::editor {

#ifdef _WIN32

// The child writes its log to a pipe of a few KB and blocks when it is full, so the pipe is emptied by a thread of its own: the editor
// polls only once per frame, and not at all while its window sleeps (that froze the player after its first lines).
struct PlayerProcess::Impl {
    HANDLE process = nullptr;
    HANDLE readPipe = nullptr;
    std::string partial;
    std::thread reader;
    std::mutex mutex;
    std::string pending; // read by the thread, taken by poll()

    void readLoop(HANDLE pipe) {
        char buffer[4096];
        for (;;) {
            DWORD got = 0;
            if (!ReadFile(pipe, buffer, static_cast<DWORD>(sizeof(buffer)), &got, nullptr) || got == 0) {
                return; // the child closed its end (it ended) or the read was cancelled
            }
            const std::lock_guard<std::mutex> lock(mutex);
            pending.append(buffer, got);
        }
    }
};

namespace {

std::wstring widen(const std::string &text) {
    if (text.empty()) {
        return {};
    }
    const int size =
        MultiByteToWideChar(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), nullptr, 0);
    std::wstring out(static_cast<size_t>(size), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), out.data(), size);
    return out;
}

std::wstring quote(const std::wstring &argument) {
    return L"\"" + argument + L"\""; // paths and scene names have no quotes inside
}

} // namespace

PlayerProcess::~PlayerProcess() {
    terminate();
    delete impl_;
}

bool PlayerProcess::running() {
    if (!impl_ || !impl_->process) {
        return false;
    }
    return WaitForSingleObject(impl_->process, 0) == WAIT_TIMEOUT;
}

bool PlayerProcess::start(const std::filesystem::path &exe,
                          const std::vector<std::string> &arguments, std::string *error) {
    STOK_PROFILE_ZONE("player process start");
    if (running()) {
        if (error) {
            *error = "The player is running already.";
        }
        return false;
    }
    poll(); // collects the end of a previous run and closes its handles
    if (!impl_) {
        impl_ = new Impl();
    }
    SECURITY_ATTRIBUTES security{sizeof(security), nullptr, TRUE};
    HANDLE read = nullptr;
    HANDLE write = nullptr;
    if (!CreatePipe(&read, &write, &security, 0)) {
        if (error) {
            *error = "cannot create a pipe for the player's output";
        }
        return false;
    }
    SetHandleInformation(read, HANDLE_FLAG_INHERIT, 0);
    std::wstring command = quote(exe.wstring());
    for (const std::string &argument : arguments) {
        command += L" " + quote(widen(argument));
    }
    STARTUPINFOW startup{};
    startup.cb = sizeof(startup);
    startup.dwFlags = STARTF_USESTDHANDLES;
    startup.hStdOutput = write;
    startup.hStdError = write;
    startup.hStdInput = GetStdHandle(STD_INPUT_HANDLE);
    PROCESS_INFORMATION info{};
    const std::wstring directory = exe.parent_path().wstring();
    const BOOL ok = CreateProcessW(nullptr, command.data(), nullptr, nullptr, TRUE,
                                   CREATE_NO_WINDOW, nullptr, directory.c_str(), &startup, &info);
    CloseHandle(write);
    if (!ok) {
        CloseHandle(read);
        if (error) {
            *error =
                "cannot start " + exe.string() + " (error " + std::to_string(GetLastError()) + ")";
        }
        return false;
    }
    CloseHandle(info.hThread);
    impl_->process = info.hProcess;
    impl_->readPipe = read;
    impl_->partial.clear();
    impl_->pending.clear();
    impl_->reader = std::thread([impl = impl_, pipe = read] { impl->readLoop(pipe); });
    ++starts_;
    STOK_LOG_INFO(PlayerProc, "started {}", exe.string());
    return true;
}

void PlayerProcess::poll() {
    if (!impl_ || !impl_->process) {
        return;
    }
    STOK_PROFILE_ZONE("player process poll");
    const bool ended = WaitForSingleObject(impl_->process, 0) != WAIT_TIMEOUT;
    if (ended && impl_->reader.joinable()) {
        impl_->reader.join(); // the pipe is at its end now: everything the child wrote is in `pending`
    }
    {
        const std::lock_guard<std::mutex> lock(impl_->mutex);
        impl_->partial += impl_->pending;
        impl_->pending.clear();
    }
    size_t start = 0;
    for (size_t at; (at = impl_->partial.find('\n', start)) != std::string::npos; start = at + 1) {
        std::string line = impl_->partial.substr(start, at - start);
        while (!line.empty() && (line.back() == '\r' || line.back() == ' ')) {
            line.pop_back();
        }
        if (!line.empty()) {
            ++lines_;
            bool compilerError = false;
            const bool compiler = isCompilerMessage(line, &compilerError); // U7: the build's cl/clang lines
            if (line.find("[error]") != std::string::npos || line.find("[critical]") != std::string::npos ||
                (compiler && compilerError)) {
                STOK_LOG_ERROR(PlayerProc, "{}", line);
            } else if (line.find("[warn") != std::string::npos || compiler) {
                STOK_LOG_WARN(PlayerProc, "{}", line);
            } else {
                STOK_LOG_INFO(PlayerProc, "{}", line);
            }
        }
    }
    impl_->partial.erase(0, start);
    if (ended) {
        DWORD code = 0;
        GetExitCodeProcess(impl_->process, &code);
        lastExit_ = static_cast<int64_t>(code);
        STOK_LOG_INFO(PlayerProc, "{} ended with exit code {}", label_, lastExit_);
        CloseHandle(impl_->process);
        CloseHandle(impl_->readPipe);
        impl_->process = nullptr;
        impl_->readPipe = nullptr;
    }
}

void PlayerProcess::terminate() {
    if (impl_ && impl_->process) {
        if (WaitForSingleObject(impl_->process, 0) == WAIT_TIMEOUT) {
            TerminateProcess(impl_->process, 1);
        }
        if (impl_->reader.joinable()) {
            CancelIoEx(impl_->readPipe, nullptr); // in case something else still holds the write end
            impl_->reader.join();
        }
        CloseHandle(impl_->process);
        CloseHandle(impl_->readPipe);
        impl_->process = nullptr;
        impl_->readPipe = nullptr;
    }
}

#else

struct PlayerProcess::Impl {};
PlayerProcess::~PlayerProcess() = default;
bool PlayerProcess::running() {
    return false;
}
bool PlayerProcess::start(const std::filesystem::path &, const std::vector<std::string> &,
                          std::string *error) {
    if (error) {
        *error = "Play in Player is only available on Windows";
    }
    return false;
}
void PlayerProcess::poll() {}
void PlayerProcess::terminate() {}

#endif

void PlayerProcess::publishStats(FrameStats &stats) const {
    stats.setCounter(statPrefix_ + ".starts", starts_);
    stats.setCounter(statPrefix_ + ".lines", lines_);
    stats.setCounter(statPrefix_ + ".last_exit_code", lastExit_);
}

} // namespace stok::editor
